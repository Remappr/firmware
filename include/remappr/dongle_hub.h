/*
 * Remappr dongle hub (architecture plan §15/§16/§17, M7). Pure C orchestration
 * core for the 2.4 GHz receiver: per-pipe bonds and sessions, the RX pipeline
 * (parse -> open -> route), pairing-window handling, the sync beacon (hop map
 * + ACK bitmap + epoch), the HID failsafe and channel hop-on-failure.
 *
 * Like the join/election/profile-slot cores, this layer never touches a
 * radio or USB: the glue (app/dongle) feeds it received ESB payloads, the
 * pairing button and time, and executes the actions it emits — HID reports
 * toward the USB composite device, TX payloads toward ESB pipes, bond
 * store/delete toward settings. So the whole receiver brain is unit-tested
 * on native_sim against the real device-side libraries before any radio
 * exists. Crypto runs through lib/radio_crypto (PSA) inside.
 *
 * Keyboard merge rule: the hub keeps one 16-byte NKRO state per keyboard
 * pipe and emits the OR-merge of all of them as THE keyboard report — two
 * bonded keyboards type into one interface (rule 8: keyboard and mouse can
 * share the dongle). A failsafe expiry clears that pipe's contribution and
 * re-emits, so a dead link can never wedge a key (§15).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_DONGLE_HUB_H_
#define REMAPPR_DONGLE_HUB_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- actions -------------------------------------------------------------- */

/** What the glue must do after feeding the hub an event — a bitmask plus the
 *  out-parameter payloads below. Apply in ascending bit order. */
enum remappr_hub_action {
	REMAPPR_HUB_ACT_NONE         = 0,
	/** Send out.kbd (16-byte NKRO merge) on the keyboard HID interface. */
	REMAPPR_HUB_ACT_KBD_REPORT   = 1u << 0,
	/** Send out.mouse on the mouse HID interface. */
	REMAPPR_HUB_ACT_MOUSE_REPORT = 1u << 1,
	/** Send out.consumer (usage, 0 = release) on the consumer interface. */
	REMAPPR_HUB_ACT_CONSUMER     = 1u << 2,
	/** Send out.system (usage, 0 = release) on the system interface. */
	REMAPPR_HUB_ACT_SYSTEM       = 1u << 3,
	/** Transmit out.tx (out.tx_len bytes) on ESB pipe out.tx_pipe as a
	 *  REMAPPR_RADIO_REPORT_PAIR frame (pairing/session handshake). */
	REMAPPR_HUB_ACT_TX           = 1u << 4,
	/** Persist out.bond (a completed pairing) for pipe out.bond->pipe. */
	REMAPPR_HUB_ACT_BOND_STORE   = 1u << 5,
	/** Deliver out.ctrl (out.ctrl_len bytes, decrypted control fragment
	 *  from out.ctrl_pipe) to the control-protocol bridge (§18). */
	REMAPPR_HUB_ACT_CTRL_RX      = 1u << 6,
	/** Drop the link with out.drop_pipe: too many MIC failures (§17).
	 *  The hub already tore the session down; the glue should log it. */
	REMAPPR_HUB_ACT_LINK_DROP    = 1u << 7,
};

/** A stored bond: everything needed to re-establish a device's session. */
struct remappr_hub_bond {
	uint8_t pipe;                          /**< 1..7 */
	uint8_t device_type;                   /**< enum remappr_radio_device_type */
	uint8_t ltk[REMAPPR_RADIO_LTK_LEN];
	uint16_t short_id;                     /**< node-bus short-id (RUCP §6); 0 = unassigned */
};

/** Out-parameters for one hub call. Valid per the returned action bits. */
struct remappr_hub_out {
	uint8_t  kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	struct remappr_radio_mouse mouse;
	uint16_t consumer;
	uint8_t  system;
	uint8_t  tx_pipe;
	/* Sized for the largest report (a sealed CTRL frame is HDR + CTRL_MAX +
	 * MIC_CTRL = REMAPPR_RADIO_PKT_MAX); PAIR frames are smaller and unaffected. */
	uint8_t  tx[REMAPPR_RADIO_PKT_MAX];
	uint8_t  tx_len;
	const struct remappr_hub_bond *bond;
	const uint8_t *ctrl;
	uint8_t  ctrl_len;
	uint8_t  ctrl_pipe;
	uint8_t  drop_pipe;
};

/* ---- configuration --------------------------------------------------------- */

struct remappr_hub_config {
	uint16_t proto_min;            /**< §36 version range we accept */
	uint16_t proto_max;
	/** ESB addressing handed to devices at pairing: one shared base, one
	 *  prefix per pipe (index 1..7; [0] unused). */
	uint8_t  addr_base[REMAPPR_PAIR_ADDR_LEN];
	uint8_t  addr_prefix[REMAPPR_RADIO_MAX_DEVICES + 1];
	/** Failsafe timeout, µs (0 = REMAPPR_RADIO_FAILSAFE_US_DEFAULT). */
	uint32_t failsafe_us;
	/** Channel-map verdict tuning (NULL members = defaults). */
	struct remappr_chanmap_config chan;
};

/* ---- hub state -------------------------------------------------------------- */

struct remappr_hub_pipe {
	bool     bonded;
	uint8_t  device_type;
	uint16_t short_id;          /**< node-bus short-id for the RUCP relay (§6); 0 = unassigned */
	uint8_t  ltk[REMAPPR_RADIO_LTK_LEN];
	struct remappr_session session;
	bool     session_up;
	/* Per-pipe input state for the merged HID outputs. */
	uint8_t  kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	bool     kbd_any;
	/* Beacon ACK bookkeeping: traffic seen since the last beacon. */
	bool     acked;
};

/* ---- RUCP relay (§6) ------------------------------------------------------- */

/** Which host transport a relayed control request originated on, so the async
 *  node reply is routed back to the right link. */
enum remappr_origin_transport {
	REMAPPR_ORIGIN_USB = 0,
	REMAPPR_ORIGIN_BLE = 1,
};

/** Pipelining depth == GET_LIMITS.max_outstanding_requests (RUCP §4.2/§12 Q1). */
#define REMAPPR_HUB_PENDING_MAX 16U

/** One in-flight host->node control request awaiting its async reply. Keyed on
 *  (origin, target_node, request_id) so two requests to different nodes that
 *  reuse a request_id never collide (§6.2 step 6). */
struct remappr_hub_pending {
	bool     in_use;
	uint8_t  origin;       /**< enum remappr_origin_transport */
	uint16_t target_node;  /**< node short-id */
	uint8_t  request_id;   /**< 0x00..0xFE; 0xFF (fire-and-forget) never stored */
	uint8_t  ns;           /**< UCH namespace, for the synthetic timeout reply (§10).
				*   The inner cmd/seq are opaque on a sealed relay (§6.3),
				*   but ns rides the cleartext outer UCH, so a timed-out
				*   node still yields a correctly-namespaced ERR_STATE. */
	uint32_t deadline_ms;  /**< now_ms + relay timeout (§10) */
};

struct remappr_hub {
	struct remappr_hub_config cfg;
	struct remappr_hub_pipe pipe[REMAPPR_RADIO_MAX_DEVICES + 1]; /**< [1..7] */
	struct remappr_hub_pending pending[REMAPPR_HUB_PENDING_MAX]; /**< RUCP §6 relay */
	struct remappr_pair_dgl pairing;   /**< pipe-0 handshake in flight */
	bool     pair_window;              /**< glue policy opens/closes (§17) */
	uint8_t  pair_pipe;                /**< pipe reserved for the pairing in flight */
	struct remappr_failsafe failsafe;
	struct remappr_chanmap chanmap;
	struct remappr_hub_bond bond_out;  /**< storage for ACT_BOND_STORE */
	uint8_t  ctrl_buf[REMAPPR_RADIO_CTRL_MAX]; /**< storage for ACT_CTRL_RX */
	/* Merged-output dedupe + held-usage bookkeeping for the failsafe. */
	uint8_t  kbd_last[REMAPPR_RADIO_KBD_PAYLOAD]; /**< last emitted merge */
	uint8_t  consumer_pipe; /**< pipe holding a nonzero consumer usage (0 = none) */
	uint8_t  system_pipe;   /**< pipe holding a nonzero system usage (0 = none) */
};

/* ==========================================================================
 * Lifecycle
 * ========================================================================== */

/**
 * Initialize: seed the channel map from the blacklist-scan output
 * (@p allowed / @p allowed_count / @p map_count as remappr_chanmap_init),
 * then restore @p bonds (@p bond_count entries, from settings). Bonded
 * devices get their failsafe armed lazily — on first traffic.
 * @p hub must be zero-initialized (PSA handle hygiene, see radio_crypto.h).
 * @return REMAPPR_RP_OK or negative remappr_radio_proto_err.
 */
int remappr_hub_init(struct remappr_hub *hub,
		     const struct remappr_hub_config *cfg,
		     const uint8_t *allowed, size_t allowed_count,
		     uint8_t map_count,
		     const struct remappr_hub_bond *bonds, size_t bond_count);

/** Tear down every session/pairing (zeroizes secrets). Bonds are the glue's
 *  to keep — re-init restores them. */
void remappr_hub_reset(struct remappr_hub *hub);

/* ==========================================================================
 * RX pipeline
 * ========================================================================== */

/**
 * Feed one received ESB payload from @p pipe (0..7). Runs parse -> (open |
 * pairing/session handshake) -> route, updates failsafe/ACK/channel
 * bookkeeping, and fills @p out per the returned action bits.
 *
 * @p now_ms feeds the §17 MIC-failure limiter, @p now_us the failsafe.
 * @return the action bitmask (>= 0), or a negative error for malformed
 * input that warranted no action (already counted in diagnostics).
 */
int remappr_hub_rx(struct remappr_hub *hub, uint8_t pipe,
		   const uint8_t *data, size_t len,
		   uint32_t now_ms, uint32_t now_us,
		   struct remappr_hub_out *out);

/**
 * Advance time (call at least once per beacon period): fires failsafe
 * expiries. A fired pipe clears its keyboard contribution — the returned
 * bits then include REMAPPR_HUB_ACT_KBD_REPORT with the re-merged state.
 * @return action bitmask.
 */
int remappr_hub_tick(struct remappr_hub *hub, uint32_t now_us,
		     struct remappr_hub_out *out);

/* ==========================================================================
 * Beacon + channel management (§15/§16)
 * ========================================================================== */

/**
 * Build this period's sync beacon into @p buf: current hop map + map_gen,
 * the ACK bitmap accumulated since the previous beacon (cleared by this
 * call), the pairing-window flag and @p epoch_us.
 * @return beacon length (>0) or negative err.
 */
int remappr_hub_beacon(struct remappr_hub *hub, uint32_t epoch_us,
		       uint8_t *buf, size_t cap);

/** Channel for the beacon period starting at @p period_index (glue hops the
 *  radio to it before transmitting the beacon). */
uint8_t remappr_hub_channel(const struct remappr_hub *hub,
			    uint32_t period_index);

/** Record an RX/CRC result on @p channel (feeds §16 hop-on-failure).
 *  @return true if the hop map changed — the NEXT beacon carries it. */
bool remappr_hub_channel_result(struct remappr_hub *hub, uint8_t channel,
				bool ok);

/* ==========================================================================
 * Pairing window (§17 — button-press TOFU; RSSI gate is glue policy)
 * ========================================================================== */

/**
 * Open/close the pairing window. Opening picks the first free pipe for the
 * next handshake; closing aborts any half-done exchange. @return the
 * reserved pipe (1..7) on open, REMAPPR_RP_OK on close, or
 * REMAPPR_RP_EINVAL when opening with all 7 pipes bonded.
 */
int remappr_hub_pair_window(struct remappr_hub *hub, bool open);

/** Delete @p pipe's bond + session (user-initiated unbond). The glue
 *  removes the persisted bond itself. @return REMAPPR_RP_OK / EINVAL. */
int remappr_hub_unbond(struct remappr_hub *hub, uint8_t pipe);

/* ==========================================================================
 * RUCP control relay (§6) — app->dongle->node downlink + reply correlation.
 * Pure logic; the app feeds host frames in and drains out->tx to the radio.
 * ========================================================================== */

/* RUCP wire constants the relay needs. Mirror include/remappr/control.h so the
 * hub stays independent of the control core (which pulls in config_store etc.).
 * A universal frame is [0xE2][UCH:8][...]; UCH = version|ns|flags|request_id|
 * target_node(2 LE)|reserved(2). Frame offsets below include the 0xE2 tag. */
#define REMAPPR_HUB_UNIVERSAL_TAG    0xE2U
#define REMAPPR_HUB_UCH_LEN          8U
#define REMAPPR_HUB_F_NS             2U    /**< frame[2] = UCH namespace      */
#define REMAPPR_HUB_F_REQUEST_ID     4U    /**< frame[4] = UCH request_id     */
#define REMAPPR_HUB_F_TARGET         5U    /**< frame[5..6] = UCH target LE   */
#define REMAPPR_HUB_REQUEST_ID_NONE  0xFFU /**< fire-and-forget sentinel      */
#define REMAPPR_HUB_RELAY_TIMEOUT_MS 1000U /**< §10 / §12 Q4 host-side expiry */
/** DONGLE-namespace node record (§5.9): u16 short_id | u8 personality | u8 pipe
 *  | u8 flags | u8 hop_count | i8 rssi | 6B device_id_tail. */
#define REMAPPR_DONGLE_NS_NODE_REC   13U

/** Assign @p short_id to @p pipe's bond (called at pairing/join, RUCP §6).
 *  @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for a bad/unbonded pipe. */
int remappr_hub_set_short_id(struct remappr_hub *hub, uint8_t pipe,
			     uint16_t short_id);

/** Map a node @p short_id to its ESB pipe (1..7), or REMAPPR_RP_EINVAL if no
 *  bonded pipe carries it. The host addresses nodes by short-id (UCH
 *  target_node); the dongle routes to the matching pipe. */
int remappr_hub_short_id_to_pipe(const struct remappr_hub *hub,
				 uint16_t short_id);

/**
 * Seal @p frame (a verbatim RUCP 0xE2 frame, <= REMAPPR_RADIO_CTRL_MAX bytes)
 * as a downlink CTRL report toward @p pipe and place it in @p out (§6.2 step 2:
 * 0xE2 is byte 0 of the CTRL payload, no extra header). The dongle session seals
 * with direction = DONGLE automatically. @return REMAPPR_HUB_ACT_TX on success
 * (drain out->tx like any TX action), or a negative error (unbonded/no session/
 * oversize/crypto).
 */
int remappr_hub_tx_control(struct remappr_hub *hub, uint8_t pipe,
			   const uint8_t *frame, size_t frame_len,
			   struct remappr_hub_out *out);

/**
 * Register an in-flight host->node request so its async reply can be matched.
 * Drops request_id 0xFF (fire-and-forget, never tabled). @return REMAPPR_RP_OK,
 * or REMAPPR_RP_ENOSPC when the table is full (caller synthesizes a host
 * ERR_STATE), or REMAPPR_RP_EINVAL.
 */
int remappr_hub_pending_add(struct remappr_hub *hub, uint8_t origin,
			    uint16_t target_node, uint8_t request_id,
			    uint8_t ns, uint32_t now_ms);

/**
 * Match an uplink reply @p frame (a 0xE2 RUCP frame received on @p pipe) to a
 * pending request and clear that slot. The (target_node) is derived from the
 * pipe's short-id and (request_id) from the frame's cleartext (outer) UCH.
 * @p out_origin receives the originating transport. @return REMAPPR_RP_OK on a
 * match, or REMAPPR_RP_EINVAL if there is no matching pending entry (drop).
 */
int remappr_hub_match_reply(struct remappr_hub *hub, const uint8_t *frame,
			    size_t len, uint8_t pipe, uint8_t *out_origin);

/**
 * Sweep expired pending entries (deadline <= @p now_ms), clearing each and
 * copying it into @p expired (up to @p cap). The app turns each into a synthetic
 * host ERR_STATE reply (§10). @return the number of entries that expired.
 */
size_t remappr_hub_pending_expire(struct remappr_hub *hub, uint32_t now_ms,
				  struct remappr_hub_pending *expired,
				  size_t cap);

/**
 * Encode a DONGLE-namespace LIST_NODES reply body (§5.9 verb 0x01) into @p resp:
 * one 14-byte record per bonded pipe {u16 short_id, u8 personality(device_type),
 * u8 pipe, u8 flags(bit0 online, bit1 bonded), u8 hop_count, i8 rssi, 6B
 * device_id_tail}. rssi/device_id_tail are 0 in this phase. @return bytes
 * written, or a negative error if @p resp_cap is too small.
 */
int remappr_dongle_ns_list_nodes(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap);

/**
 * Encode a DONGLE-namespace GET_NODE_INFO reply (§5.9 verb 0x02) for @p short_id
 * into @p resp (one LIST_NODES record). @return bytes written (14), or
 * REMAPPR_RP_EINVAL if @p short_id is unknown / @p resp_cap too small.
 */
int remappr_dongle_ns_get_node_info(const struct remappr_hub *hub,
				    uint16_t short_id, uint8_t *resp,
				    size_t resp_cap);

/** A host-frame routing decision (RUCP §6.2 step 1-4), made by the pure
 *  dongle_route_decide() so the app loop stays a thin adapter. */
enum remappr_dongle_route {
	REMAPPR_ROUTE_DROP = 0,  /**< not a 0xE2 frame / malformed → ignore */
	REMAPPR_ROUTE_LOCAL_NS,  /**< DONGLE namespace, target 0 → serve locally */
	REMAPPR_ROUTE_RELAY,     /**< target != 0 → inject downlink to .pipe */
	REMAPPR_ROUTE_NO_NODE,   /**< target != 0 but no bonded pipe → host ERR_STATE */
};

struct remappr_dongle_route_out {
	enum remappr_dongle_route kind;
	uint8_t  ns;          /**< UCH namespace */
	uint8_t  request_id;  /**< UCH request_id */
	uint16_t target_node; /**< UCH target_node */
	uint8_t  pipe;        /**< resolved pipe for RELAY (1..7) */
};

/**
 * Decide how the dongle should handle a host control frame @p req (RUCP §6.2).
 * Pure: peels the UCH, classifies, and (for a relay) resolves the pipe. Does not
 * touch the radio. @return REMAPPR_RP_OK with @p d filled.
 */
int remappr_dongle_route_decide(const struct remappr_hub *hub,
				const uint8_t *req, size_t len,
				struct remappr_dongle_route_out *d);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DONGLE_HUB_H_ */
