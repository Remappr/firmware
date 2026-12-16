/*
 * Remappr dongle hub (architecture plan §15/§16/§17, M7). Pure C orchestration
 * core for the 2.4 GHz receiver: per-pipe bonds and sessions, the RX pipeline
 * (parse -> open -> route), pairing-window handling, the sync beacon (hop map
 * + ACK bitmap + epoch), the HID failsafe and the channel map (PER verdicts,
 * user-triggered changes rolled out a slot at a time).
 *
 * Like the join/election/profile-slot cores, this layer never touches a
 * radio or USB: the glue (app/remappr/src/dongle) feeds it received ESB payloads, the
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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DONGLE_HUB_H_
#define REMAPPR_DONGLE_HUB_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/identity.h>
#include <remappr/node_uid.h>
#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>
#include <remappr/wire_constants.h>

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
	/** Send out.gamepad (the joystick's 17-byte report, verbatim) on the
	 *  gamepad HID interface (input-layout plan §7). */
	REMAPPR_HUB_ACT_GAMEPAD      = 1u << 8,
	/** An ESB peer POLL (§8.4) opened: out.poll_us is the follower's send
	 *  time, for the echo (lib/peer_link). Peer images only. */
	REMAPPR_HUB_ACT_POLL         = 1u << 9,
};

/** A stored bond: everything needed to re-establish a device's session. */
struct remappr_hub_bond {
	uint8_t pipe;                          /**< 1..7 */
	uint8_t device_type;                   /**< enum remappr_radio_device_type */
	uint8_t node_role;                     /**< §5 election-role low byte (0 = unknown); persisted so the master survives a reboot-warm resume */
	uint8_t ltk[REMAPPR_RADIO_LTK_LEN];
	uint16_t short_id;                     /**< node-bus short-id (RUCP §6); 0 = unassigned */
	/** Stable node identity from the v2 PAIR_REQ (§5.9 device_id_tail). The hub
	 *  matches it on re-pair to reuse this pipe instead of leaking a new one.
	 *  All-zero = legacy/unknown bond (never matched). */
	uint8_t device_id[REMAPPR_PAIR_DEVICE_ID_LEN];
	/** The node's own UID (what its USB/BLE links report), read once over the
	 *  relay and kept beside the bond; uid_known false until then. */
	uint8_t uid[REMAPPR_NODE_UID_LEN];
	bool uid_known;
};

/** The merged keyboard report the hub emits: [modifiers][21-byte bitmap],
 *  usages 0..0x77 from KBD_STATE and 0x78..0xA7 from KBD_EXT — the NKRO
 *  report layout (hid_report.h REMAPPR_KBD_NKRO_LEN). */
#define REMAPPR_HUB_KBD_LEN (REMAPPR_RADIO_KBD_PAYLOAD + REMAPPR_RADIO_KBD_EXT_PAYLOAD)

/** Out-parameters for one hub call. Valid per the returned action bits. */
struct remappr_hub_out {
	uint8_t  kbd[REMAPPR_HUB_KBD_LEN];
	struct remappr_radio_mouse mouse;
	uint16_t consumer;
	uint8_t  system;
	uint8_t  gamepad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];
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
#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
	/** The input report's capture age, µs (UINT16_MAX = that old or older):
	 *  set with every input action on an ESB peer image (§8.4). */
	uint16_t age_us;
#endif
#if defined(CONFIG_REMAPPR_PEER_LINK)
	uint32_t poll_us; /**< the POLL's send time, with REMAPPR_HUB_ACT_POLL */
#endif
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
	/** §5.9 roster-liveness horizon, µs (0 =
	 *  REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT) — how long a silent node keeps
	 *  reading online in the node directory. */
	uint32_t roster_live_us;
	/** Channel-map verdict tuning (NULL members = defaults). */
	struct remappr_chanmap_config chan;
};

/* ---- hub state -------------------------------------------------------------- */

struct remappr_hub_pipe {
	/* Field order is size-driven (the table is per pipe): the 8-byte-aligned
	 * session leads, then wider fields, then arrays, with every byte-wide
	 * field last (136 B per pipe with KBD_EXT and the mouse buttons). */
	struct remappr_session session;
	uint32_t ctrl_owner_deadline_ms; /**< §6.4 lease expiry (see ctrl_owner) */
	uint16_t short_id;          /**< node-bus short-id for the RUCP relay (§6); 0 = unassigned */
	uint8_t  ltk[REMAPPR_RADIO_LTK_LEN];
	/* Per-pipe input state for the merged HID outputs. */
	uint8_t  kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t  kbd_ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD]; /**< usages 0x78..0xA7 */
	uint8_t  mouse_buttons; /**< this pipe's held mouse buttons (merged by OR) */
	uint8_t  device_id[REMAPPR_PAIR_DEVICE_ID_LEN]; /**< stable node identity (re-pair reuse); all-0 = unknown */
	bool     bonded;
	uint8_t  device_type;
	/** §5 topology role: low byte of the node's enum remappr_node_role election
	 *  mask, learned from the v3 PAIR_REQ (0 = unknown, e.g. a v2/legacy node).
	 *  The MAIN bits (REMAPPR_NODE_ROLE_MASTER_MASK) mark the master node; a live
	 *  node-bus handover later refreshes it via remappr_hub_node_set_role(). */
	uint8_t  node_role;
	bool     session_up;
	bool     kbd_any;
	/* Beacon ACK bookkeeping: beacons left that carry this pipe's ACK bit
	 * (REMAPPR_RADIO_ACK_HOLD_PERIODS after the session accepted a frame). */
	uint8_t  ack_hold;
	/* §6.4 relay control-session ownership (per (origin_transport, target_node);
	 * target_node maps 1:1 to a pipe). The host-via-dongle control owner of this
	 * node — REMAPPR_ORIGIN_NONE when unclaimed. A relay-local lease, never on the
	 * wire and not the request_id; a backstop guard, the node enforces end-to-end. */
	uint8_t  ctrl_owner;
	/* §5.9 node-directory telemetry, surfaced in DONGLE.LIST_NODES. The node
	 * reports battery over the 2.4 GHz link (bench-gated uplink); hop_count /
	 * rssi are filled by the radio glue. battery_soc defaults to
	 * REMAPPR_BATTERY_SOC_UNKNOWN (0xFF) so an un-reported node reads "unknown". */
	uint8_t  hop_count;   /**< relay depth, 0 = directly behind the dongle */
	int8_t   rssi;        /**< last-seen RSSI in dBm, 0 = unknown */
	uint8_t  battery_soc; /**< 0..100, or 0xFF = unknown */
	uint8_t  battery_flags; /**< REMAPPR_BATTERY_FLAG_* from the last report */
};

/* ---- RUCP relay (§6) ------------------------------------------------------- */

/** Which host transport a relayed control request originated on, so the async
 *  node reply is routed back to the right link. REMAPPR_ORIGIN_NONE is the
 *  unclaimed sentinel for the §6.4 relay owner (NOT a real transport — and it
 *  must NOT be 0, which is a valid origin: a zero-init pipe would falsely read
 *  as USB-owned). */
enum remappr_origin_transport {
	REMAPPR_ORIGIN_USB = 0,
	REMAPPR_ORIGIN_BLE = 1,
	/** The dongle itself (reading a node's UID): its replies stay here. */
	REMAPPR_ORIGIN_SELF = 2,
	REMAPPR_ORIGIN_NONE = 0xFF,
};

/** Cluster members kept per node for the dongle's identity report (a node that
 *  coordinates a cluster lists its members in its own identity block). */
#if defined(CONFIG_REMAPPR_DONGLE_HUB_NODE_MEMBERS) && REMAPPR_IDENTITY_NODES_MAX > 0
#define REMAPPR_HUB_NODE_MEMBERS CONFIG_REMAPPR_DONGLE_HUB_NODE_MEMBERS
#else
#define REMAPPR_HUB_NODE_MEMBERS 0
#endif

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
	bool     member_more;  /**< the CLUSTER.RELAY reply in flight carries a member
				*   frame with more to follow (§7.4) */
};

struct remappr_hub {
	struct remappr_hub_config cfg;
	struct remappr_hub_pipe pipe[REMAPPR_RADIO_MAX_DEVICES + 1]; /**< [1..7] */
	/** Each node's UID (usb-ids plan 12.6), so a host matches it to the same
	 *  device's other links; beside the pipe table to keep a pipe's size. */
	uint8_t node_uid[REMAPPR_RADIO_MAX_DEVICES + 1][REMAPPR_NODE_UID_LEN];
	/** Bit n: node_uid[n] is known. Set after the UID is written (release),
	 *  so a reader on another thread that sees the bit sees the whole UID. */
	uint8_t uid_known;
#if REMAPPR_HUB_NODE_MEMBERS > 0
	/** Bit n: the node on pipe n coordinates a cluster; its identity is read
	 *  again each round so its member list stays current. */
	uint8_t coord_pipes;
	/** Each node's cluster members, from its identity block (IDN_MEMBER). */
	struct remappr_identity_node node_members[REMAPPR_RADIO_MAX_DEVICES + 1]
						 [REMAPPR_HUB_NODE_MEMBERS];
	/** Valid entries in node_members[n]; written after the entries (release). */
	uint8_t node_member_n[REMAPPR_RADIO_MAX_DEVICES + 1];
#endif
	struct remappr_hub_pending pending[REMAPPR_HUB_PENDING_MAX]; /**< RUCP §6 relay */
	struct remappr_pair_dgl pairing;   /**< pipe-0 handshake in flight */
	bool     pair_window;              /**< glue policy opens/closes (§17) */
	uint8_t  pair_pipe;                /**< pipe reserved for the pairing in flight */
	/** First free pipe reserved when the window opened. A re-pair REQ may point
	 *  pair_pipe at the re-pairing node's own bonded pipe; every other REQ must
	 *  fall back to THIS, never to a pipe a previous REQ redirected. */
	uint8_t  pair_free_pipe;
	struct remappr_failsafe failsafe;
	struct remappr_chanmap chanmap;
	struct remappr_hub_bond bond_out;  /**< storage for ACT_BOND_STORE */
	uint8_t  ctrl_buf[REMAPPR_RADIO_CTRL_MAX]; /**< storage for ACT_CTRL_RX */
	/* Merged-output dedupe + held-usage bookkeeping for the failsafe. */
	uint8_t  kbd_last[REMAPPR_HUB_KBD_LEN]; /**< last emitted merge */
	uint8_t  consumer_pipe; /**< pipe holding a nonzero consumer usage (0 = none) */
	uint8_t  system_pipe;   /**< pipe holding a nonzero system usage (0 = none) */
	uint8_t  mouse_pipe;    /**< pipe holding mouse buttons down (0 = none) */
	uint8_t  gamepad_pipe;  /**< pipe holding the gamepad off neutral (0 = none) */
	/** HID releases owed by an unbond (REMAPPR_HUB_ACT_KBD_REPORT / _MOUSE_REPORT
	 *  / _CONSUMER / _SYSTEM / _GAMEPAD bits): remappr_hub_unbond has no
	 *  out-param and clears the pipe's failsafe, so the next remappr_hub_tick
	 *  emits them instead. */
	uint16_t release_pending;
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
 * Also emits the releases an unbond left owed (hub->release_pending).
 * @return action bitmask.
 */
int remappr_hub_tick(struct remappr_hub *hub, uint32_t now_us,
		     struct remappr_hub_out *out);

/* ==========================================================================
 * Beacon + channel management (§15/§16)
 * ========================================================================== */

/**
 * Build this period's sync beacon into @p buf: current hop map + map_gen,
 * the ACK bitmap (pipes whose session accepted a frame within the last
 * REMAPPR_RADIO_ACK_HOLD_PERIODS beacons; this call counts one down), the
 * pairing-window flag and @p epoch_us.
 * @return beacon length (>0) or negative err.
 */
int remappr_hub_beacon(struct remappr_hub *hub, uint32_t epoch_us,
		       uint8_t *buf, size_t cap);

/** Channel for hop dwell @p period_index (= beacon period number /
 *  REMAPPR_RADIO_HOP_PERIODS; the glue hops the radio to it before
 *  transmitting the dwell's beacon). */
uint8_t remappr_hub_channel(const struct remappr_hub *hub,
			    uint32_t period_index);

/** Record an RX/CRC result on @p channel (feeds the §16 PER verdicts; the map
 *  itself changes only through CHANGE_CHANNELS).
 *  @return true when this result closed a window over the failure threshold. */
bool remappr_hub_channel_result(struct remappr_hub *hub, uint8_t channel,
				bool ok);

/** Stored hop map: {u8 version(=1), u8 map_gen, u8 map_count, u8 pool_count,
 *  map_count x u8 map, pool_count x u8 pool}. */
#define REMAPPR_HUB_CHANMAP_BLOB_MAX \
	(4U + REMAPPR_RADIO_HOP_MAX + REMAPPR_RADIO_CHANNEL_MAX + 1U)

/** Encode the hub's hop map + pool for storage (every node remembers the map,
 *  so a dongle reboot must keep it). @return bytes written or a negative err. */
int remappr_hub_chanmap_save(const struct remappr_hub *hub, uint8_t *out, size_t cap);

/** Restore a stored hop map (remappr_chanmap_restore rules: same channels as
 *  the seed gave, same map count). @return REMAPPR_RP_OK or a negative err;
 *  on error the seed map stays. */
int remappr_hub_chanmap_load(struct remappr_hub *hub, const uint8_t *in, size_t len);

/* ==========================================================================
 * Pairing window (§17 — button-press TOFU; RSSI gate is glue policy)
 * ========================================================================== */

/**
 * Open/close the pairing window. Opening picks the first free pipe for the
 * next handshake; closing aborts any half-done exchange and also ends a
 * completed one's PAIR_DONE replay (the glue therefore defers the close of a
 * just-bonded exchange for a grace period, see app/remappr/src/dongle). @return the
 * reserved pipe (1..7) on open, REMAPPR_RP_OK on close, or
 * REMAPPR_RP_EINVAL when opening with all 7 pipes bonded.
 */
int remappr_hub_pair_window(struct remappr_hub *hub, bool open);

/** Delete @p pipe's bond + session (user-initiated unbond). The glue
 *  removes the persisted bond itself. Any key / consumer / system usage the
 *  pipe still held is released by the next remappr_hub_tick (the failsafe that
 *  would otherwise release it is cleared with the bond).
 *  @return REMAPPR_RP_OK / EINVAL. */
int remappr_hub_unbond(struct remappr_hub *hub, uint8_t pipe);

/* ==========================================================================
 * RUCP control relay (§6) — app->dongle->node downlink + reply correlation.
 * Pure logic; the app feeds host frames in and drains out->tx to the radio.
 * ========================================================================== */

/* RUCP wire constants the relay needs. Aliased from wire_constants.h (the single
 * source of truth) so the hub stays independent of the control core — which
 * pulls in config_store etc. — without re-declaring literals kept in sync by
 * hand. A universal frame is [0xE2][UCH:8][...]; UCH = version|ns|flags|
 * request_id|target_node(2 LE)|reserved(2). Frame offsets below include the
 * 0xE2 tag and are hub-local (control.h models the UCH as a struct, not offsets). */
#define REMAPPR_HUB_UNIVERSAL_TAG    REMAPPR_WIRE_UNIVERSAL_TAG
#define REMAPPR_HUB_UCH_LEN          REMAPPR_WIRE_UCH_LEN
#define REMAPPR_HUB_UCH_VERSION      REMAPPR_WIRE_UCH_VERSION
#define REMAPPR_HUB_F_NS             2U    /**< frame[2] = UCH namespace      */
#define REMAPPR_HUB_F_FLAGS          3U    /**< frame[3] = UCH flags          */
#define REMAPPR_HUB_F_REQUEST_ID     4U    /**< frame[4] = UCH request_id     */
#define REMAPPR_HUB_F_TARGET         5U    /**< frame[5..6] = UCH target LE   */
#define REMAPPR_HUB_F_FRAG_IDX       7U    /**< frame[7] = UCH fragment index */
#define REMAPPR_HUB_REQUEST_ID_NONE  REMAPPR_WIRE_UCH_REQUEST_ID_NONE
/* §9.2 FRAG-chain marker in the UCH flags byte: set on every fragment of a
 * multi-frame reply except the last, so the relay keeps the pending entry alive
 * until the whole chain has routed home. */
#define REMAPPR_HUB_UCH_FLAG_FRAG_MORE REMAPPR_WIRE_UCH_FLAG_FRAG_MORE
#define REMAPPR_HUB_RELAY_TIMEOUT_MS 1000U /**< §10 / §12 Q4 host-side expiry */
/* §19 handshake verbs — aliased so the relay can peek a universal handshake
 * without linking the control core. */
#define REMAPPR_HUB_CMD_AUTH_BEGIN   REMAPPR_WIRE_CMD_AUTH_BEGIN
#define REMAPPR_HUB_CMD_AUTH_FINISH  REMAPPR_WIRE_CMD_AUTH_FINISH
/* §6.4 relay-owner lease: the dongle cannot observe the end-to-end app<->node
 * session closing, so ownership is leased (refreshed on each forward from the
 * owner) and auto-frees an abandoned node. >> the 1 s relay request timeout. */
#define REMAPPR_HUB_CTRL_OWNER_TTL_MS 10000U
/** DONGLE-namespace node record (§5.9): u16 short_id | u8 personality | u8 pipe
 *  | u8 flags | u8 hop_count | i8 rssi | 6B device_id_tail | u8 battery_soc
 *  (0..100, 0xFF = unknown) | u8 node_role (§5 election-role low byte, 0 =
 *  unknown). flags bit0 online, bit1 bonded, bit2 secured, bit3 master, bit4
 *  charging. */
#define REMAPPR_DONGLE_NS_NODE_REC   15U

/** §5.9 node-record flag bits (record byte 4). */
#define REMAPPR_DONGLE_NODE_F_ONLINE  0x01U
#define REMAPPR_DONGLE_NODE_F_BONDED  0x02U
#define REMAPPR_DONGLE_NODE_F_SECURED 0x04U
#define REMAPPR_DONGLE_NODE_F_MASTER  0x08U /**< holds a MAIN election bit (master) */
#define REMAPPR_DONGLE_NODE_F_CHARGING 0x10U /**< its last battery report said charging */

/** The MAIN bits of a node_role byte: STANDALONE_MAIN (0x01) | CLUSTER_MAIN
 *  (0x02) from enum remappr_node_role (node_election.h). Kept as a literal so
 *  this header need not pull in node_proto.h; hub_relay.c BUILD_ASSERTs the match. */
#define REMAPPR_NODE_ROLE_MASTER_MASK 0x03U

/** True when @p node_role marks the node as a cluster/standalone MAIN (master). */
static inline bool remappr_node_role_is_coordinator(uint8_t node_role)
{
	return (node_role & REMAPPR_NODE_ROLE_MASTER_MASK) != 0U;
}

/** Assign @p short_id to @p pipe's bond (called at pairing/join, RUCP §6).
 *  @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for a bad/unbonded pipe. */
int remappr_hub_set_short_id(struct remappr_hub *hub, uint8_t pipe,
			     uint16_t short_id);

/** Map a node @p short_id to its ESB pipe (1..7), or REMAPPR_RP_EINVAL if no
 *  bonded pipe carries it. The host addresses nodes by short-id (UCH
 *  target_node); the dongle routes to the matching pipe. */
int remappr_hub_short_id_to_pipe(const struct remappr_hub *hub,
				 uint16_t short_id);

/** Record @p pipe's last-reported battery state-of-charge (0..100, or 0xFF =
 *  unknown) and its REMAPPR_BATTERY_FLAG_* @p flags (0 from a one-byte report)
 *  for the §5.9 node directory. Called by the radio glue when a node's battery
 *  telemetry arrives. @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for a
 *  bad/unbonded pipe. */
int remappr_hub_node_set_battery(struct remappr_hub *hub, uint8_t pipe,
				 uint8_t soc_percent, uint8_t flags);

/** Record @p pipe's link telemetry (relay @p hop_count, @p rssi in dBm) for the
 *  §5.9 node directory. Called by the radio glue per received packet.
 *  @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for a bad/unbonded pipe. */
int remappr_hub_node_set_link(struct remappr_hub *hub, uint8_t pipe,
			      uint8_t hop_count, int8_t rssi);

/** Update @p pipe's §5 topology role (low byte of enum remappr_node_role) for the
 *  node directory. The v3 PAIR_REQ seeds it at bond time; call this when a live
 *  node-bus election/handover changes which node is master (P7). @p node_role's
 *  MAIN bits (REMAPPR_NODE_ROLE_MASTER_MASK) mark the master.
 *  @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for a bad/unbonded pipe. */
int remappr_hub_node_set_role(struct remappr_hub *hub, uint8_t pipe,
			      uint8_t node_role);

/** Find the bonded pipe of the current master (a node holding a MAIN election
 *  bit, §5), preferring a CLUSTER_MAIN over a STANDALONE_MAIN. @return the pipe
 *  (1..7), or REMAPPR_RP_EINVAL when no bonded node reports a MAIN role (e.g.
 *  only v2/legacy nodes, which never carry a role). */
int remappr_hub_coordinator_pipe(const struct remappr_hub *hub);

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
 * Seal a bond-REVOKE notice toward @p pipe (§17 re-pair fast-path): tell an
 * ONLINE node the dongle has forgotten it so it drops its bond and re-arms at
 * once, rather than waiting for resume failures. Place it in @p out (drain
 * out->tx like any TX action). Empty sealed payload — authenticated by the live
 * session so a spoof can't force it. Call BEFORE unbonding the pipe (it needs
 * the session). @return REMAPPR_HUB_ACT_TX, or REMAPPR_RP_EINVAL when the pipe
 * has no live session (offline — the node re-arms via its own resume-failure
 * fallback instead), or a negative crypto error.
 */
int remappr_hub_revoke(struct remappr_hub *hub, uint8_t pipe,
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
 * True iff a request to @p target_node with @p request_id from an origin OTHER
 * than @p origin is in flight. Replies match on (node, request_id) only, so
 * sending a second one would let either origin take the other's reply: check
 * before transmitting and hold off. 0xFF (never tabled) never clashes. Pure.
 */
bool remappr_hub_pending_clash(const struct remappr_hub *hub, uint8_t origin,
			       uint16_t target_node, uint8_t request_id);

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
 * §6.4 relay owner guard. True iff a relayed UNIVERSAL frame is a §19 handshake
 * (AUTH_BEGIN/FINISH) — i.e. [0xE2][UCH ver=2][inner 0x60/0x61]. The two sealed
 * universal forms are excluded by construction (a handshake is never sealed).
 * Pure; mirrors remappr_ctrl_frame_is_handshake for the relay's universal-only
 * view, so the dongle agrees with the node without linking the control core.
 */
bool remappr_hub_frame_is_handshake(const uint8_t *req, size_t n);

/**
 * §6.4 relay single-active-connection guard (defense-in-depth — the node also
 * enforces this end-to-end). True iff @p is_handshake and @p pipe's relayed
 * control session is currently owned (lease unexpired) by an origin OTHER than
 * @p origin: forward such a handshake would let a different host barge into a
 * live session. An unclaimed pipe, an expired lease, or a handshake from the
 * owning origin never blocks. Pure.
 */
bool remappr_hub_relay_handshake_blocks(const struct remappr_hub *hub,
					uint8_t pipe, uint8_t origin,
					bool is_handshake, uint32_t now_ms);

/**
 * Update @p pipe's relay owner AFTER forwarding a frame from @p origin: a
 * handshake from the owning/unclaimed/expired origin claims the node; the
 * owner's traffic (handshake or sealed) refreshes its lease. A non-handshake to
 * an unowned pipe never claims. Pure (call only when the frame was forwarded).
 */
void remappr_hub_relay_owner_after(struct remappr_hub *hub, uint8_t pipe,
				   uint8_t origin, bool is_handshake,
				   uint32_t now_ms);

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
 * one REMAPPR_DONGLE_NS_NODE_REC-byte record per bonded pipe {u16 short_id, u8
 * personality(device_type), u8 pipe, u8 flags(bit0 online=radio-live, bit1
 * bonded, bit2 secured=session-up & online, bit3 master=holds a MAIN election
 * bit), u8 hop_count, i8 rssi, 6B device_id_tail, u8 battery_soc, u8 node_role}.
 * online is radio liveness (§15 failsafe), NOT the crypto session — a bonded node
 * heard but not yet resumed still reads online; secured layers session_up on top.
 * node_role (§5, low byte of enum remappr_node_role) is learned from the v3
 * PAIR_REQ (0 = unknown for a v2/legacy node); master = its MAIN bits.
 * hop_count/rssi/battery_soc come from the per-pipe telemetry set by
 * remappr_hub_node_set_link / _set_battery (the radio uplink that drives them is
 * bench-gated); device_id_tail is the node's v2+ PAIR_REQ identity (all-0 for a
 * legacy bond).
 * @return bytes written, or a negative error if @p resp_cap is too small.
 */
int remappr_dongle_ns_list_nodes(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap);

/**
 * Encode a DONGLE-namespace GET_NODE_INFO reply (§5.9 verb 0x02) for @p short_id
 * into @p resp (one LIST_NODES record). @return bytes written
 * (REMAPPR_DONGLE_NS_NODE_REC), or REMAPPR_RP_EINVAL if @p short_id is unknown /
 * @p resp_cap too small.
 */
int remappr_dongle_ns_get_node_info(const struct remappr_hub *hub,
				    uint16_t short_id, uint8_t *resp,
				    size_t resp_cap);

/**
 * Encode a DONGLE-namespace GET_MASTER reply (§5.9 verb 0x06) into @p resp: the
 * one LIST_NODES record of the current master node (remappr_hub_coordinator_pipe).
 * @return bytes written (REMAPPR_DONGLE_NS_NODE_REC), or REMAPPR_RP_EINVAL when no
 * bonded node reports a MAIN role / @p resp_cap too small.
 */
/**
 * A pipe whose node is secured (online, session up) and has a short-id but no
 * known UID yet, or coordinates a cluster (its member list is re-read), skipping
 * the pipes in @p skip (bit n = pipe n): the next node the dongle should ask for
 * its identity. @return the pipe, or -1 for none.
 */
int remappr_hub_uid_wanted(const struct remappr_hub *hub, uint8_t skip);

/** Record @p pipe's node UID (read from its identity block).
 *  @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for an unbonded pipe. */
int remappr_hub_set_node_uid(struct remappr_hub *hub, uint8_t pipe,
			     const uint8_t uid[REMAPPR_NODE_UID_LEN]);

/**
 * The bonded nodes whose UID is known, as identity node fields (usb-ids plan
 * 12.6): UID, personality, online/secured state. A node without a UID is left
 * out, since a host could not tell it from another. @return entries written.
 */
size_t remappr_hub_identity_nodes(const struct remappr_hub *hub,
				  struct remappr_identity_node *out, size_t cap);

#if REMAPPR_HUB_NODE_MEMBERS > 0
/**
 * Record what @p pipe's node said in its identity block @p block: whether it
 * coordinates a cluster, and its members (node fields marked IDN_MEMBER).
 * @return REMAPPR_RP_OK, or REMAPPR_RP_EINVAL for an unbonded pipe or a bad block.
 */
int remappr_hub_set_node_members(struct remappr_hub *hub, uint8_t pipe,
				 const uint8_t *block, size_t len);
#endif

#if REMAPPR_IDENTITY_NODES_MAX > 0
/** The dongle's own GET_IDENTITY reply in flight: the inner response
 *  [cmd|seq|status|0|u16 len|identity block] rebuilt from its frames (§9.2). */
struct remappr_hub_uid_rx {
	uint8_t buf[6U + REMAPPR_IDENTITY_MAX_LEN];
	uint16_t len;
};

/**
 * Feed one reply frame ([0xE2][UCH][inner...]) of the dongle's own
 * GET_IDENTITY request to a node. Frames of one FRAG chain are joined; a
 * single-frame reply needs no flags. Zero @p rx before the first frame.
 *
 * @return 1 when the reply is whole and carries a UID (copied to @p uid), 0
 *         when more frames follow, or REMAPPR_RP_EINVAL when the reply is an
 *         error, malformed, or has no valid identity (give up on this ask).
 */
int remappr_hub_uid_reply(struct remappr_hub_uid_rx *rx, const uint8_t *frame,
			  size_t len, uint8_t uid[REMAPPR_NODE_UID_LEN]);
#endif

int remappr_dongle_ns_get_coordinator(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap);

/** §5.9 GET_LINK_STATS (verb 0x08) reply header: {u8 version(=1), u8 map_count,
 *  u8 map_gen, u8 pool_count, u16 window LE, u8 fail_pct, u8 flags}. flags bit0
 *  = a CHANGE_CHANNELS plan is still rolling out (was rsvd 0). */
#define REMAPPR_DONGLE_NS_LINK_STATS_HDR 8U
/** … followed by map_count per-channel records: {u8 channel, u8 last_fail_pct,
 *  u16 ok LE, u16 fail LE} — the live §16 PER window (resets each verdict) and
 *  the failure %% of the last full window (0xFF = none yet; was rsvd 0). */
#define REMAPPR_DONGLE_NS_CHAN_REC       6U
#define REMAPPR_DONGLE_NS_LINK_F_PLAN    0x01U

/**
 * Encode a DONGLE-namespace GET_LINK_STATS reply (§5.9 verb 0x08) into @p resp:
 * the §16 hop map with its live per-channel PER window — header (layout above)
 * then one REMAPPR_DONGLE_NS_CHAN_REC record per active map slot. map_gen is
 * the beacon-mirrored change counter (bumps once per changed slot, wraps at
 * 256); ok/fail are the CURRENT window counters (reset after each verdict, so
 * they read < window).
 * @return bytes written, or REMAPPR_RP_EINVAL if @p resp_cap is too small.
 */
int remappr_dongle_ns_link_stats(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap);

/** §5.9 CHANGE_CHANNELS (verb 0x0B) arg: {u8 mode} — mode 0 = replace the
 *  channels whose last window failed (the dongle picks from its pool); mode 1 =
 *  {u8 mode, u8 n, n x u8 channel}: an explicit map (n = map_count, every channel
 *  a map or pool channel, no repeats). */
#define REMAPPR_DONGLE_CHCH_MODE_BAD  0U
#define REMAPPR_DONGLE_CHCH_MODE_LIST 1U
/** CHANGE_CHANNELS reply header: {u8 version(=1), u8 planned slots,
 *  u8 map_gen once applied, u8 map_count}, then map_count x u8: the map being
 *  rolled out. planned 0 = nothing to change (no plan started). */
#define REMAPPR_DONGLE_NS_CHCH_HDR    4U

/**
 * Serve a DONGLE-namespace CHANGE_CHANNELS (§5.9 verb 0x0B): plan the change on
 * the hub's chanmap (not applied yet: the glue steps it one slot at a time) and
 * encode the reply. The caller answers ERR_STATE itself while a plan is active.
 * @return bytes written, or REMAPPR_RP_EINVAL for a malformed / refused arg or
 *         a too-small @p resp_cap.
 */
int remappr_dongle_ns_change_channels(struct remappr_hub *hub, const uint8_t *arg,
				      size_t arg_len, uint8_t *resp, size_t resp_cap);

/** §5.9 GET_PIPE_TABLE (verb 0x09) reply header: {u8 version(=1), u8 count(=7),
 *  u8 pair_window(0/1), u8 pair_pipe (pipe reserved by an in-flight pairing,
 *  0 = none)}. */
#define REMAPPR_DONGLE_NS_PIPE_TABLE_HDR 4U
/** … followed by count fixed records, one per radio pipe 1..7 (bonded or not):
 *  {u8 pipe, u8 flags, u16 short_id LE, u8 device_type, u8 node_role,
 *   u8 ctrl_owner (enum remappr_origin_transport; 0xFF = unleased),
 *   u8 hop_count}. */
#define REMAPPR_DONGLE_NS_PIPE_REC       8U

/** §5.9 pipe-record flag bits (record byte 1). */
#define REMAPPR_DONGLE_PIPE_F_BONDED      0x01U /**< bond present (RAM view)   */
#define REMAPPR_DONGLE_PIPE_F_SESSION     0x02U /**< crypto session up         */
#define REMAPPR_DONGLE_PIPE_F_ONLINE      0x04U /**< roster-live (§15 horizon) */
#define REMAPPR_DONGLE_PIPE_F_HAS_ID      0x08U /**< non-zero device_id stored */
#define REMAPPR_DONGLE_PIPE_F_CTRL_LEASED 0x10U /**< §6.4 relay owner leased   */

/**
 * Encode a DONGLE-namespace GET_PIPE_TABLE reply (§5.9 verb 0x09) into @p resp:
 * the RAW radio pipe table — every pipe 1..7 whether bonded or not, plus the
 * pairing-window state. This is the diagnosis view LIST_NODES hides: an
 * incomplete bond that never got a short-id (unforgettable via FORGET_NODE), a
 * pipe reserved by a stuck pairing, or a §6.4 control lease pinning a node all
 * show here, so a host can see WHY a pair/forget is refused.
 * @return bytes written, or REMAPPR_RP_EINVAL if @p resp_cap is too small.
 */
int remappr_dongle_ns_pipe_table(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap);

/* ---- §7.2 dongle self-identification (COMMON ns, target_node == 0) ----------
 * The dongle answers the COMMON discovery verbs about ITSELF so a host (the app /
 * control_cli) identifies it as a ROLE_DONGLE device and lands on the node
 * roster. The config fields come from the caller (a dongle with the
 * device-config service reports its store; one without reports none). Wire
 * layout mirrors control.c h_device_info / h_personality_map and the §7.4
 * GET_LIMITS reply. */

/** What the dongle reports about itself (§7.2). A dongle built without a config
 *  store leaves the config fields zero (schema 0, no active config, capacity 0). */
struct remappr_dongle_self {
	uint8_t  fw_major;
	uint8_t  fw_minor;
	uint8_t  fw_patch;
	uint16_t schema_version;   /* config blob reader version; 0 = no store */
	bool     has_active;       /* a config is stored and applied           */
	uint32_t config_version;   /* its header config_version                */
	uint16_t max_config_bytes; /* largest config accepted; 0 = no store    */
	bool     can_enter_bootloader; /* serves DONGLE.ENTER_BOOTLOADER (0x0A) */
	uint32_t hw_caps;          /* enum remappr_capability bits it reports */
	uint32_t function_bits;    /* REMAPPR_FN_* host interfaces it built   */
	uint8_t  uid_len;          /* 0 = no chip id, else REMAPPR_NODE_UID_LEN */
	uint8_t  uid[REMAPPR_NODE_UID_LEN]; /* its chip UID (§9.4)          */
};

/** Encode the §7.2 GET_DEVICE_INFO 16-byte record: proto_min | proto_max(>=2) |
 *  schema_version | fw{major,minor,patch} | hw_rev(0) | has_active |
 *  config_version, from @p self. @return 16, or REMAPPR_RP_ENOSPC if
 *  @p resp_cap < 16. */
int remappr_dongle_self_device_info(const struct remappr_dongle_self *self,
				    uint8_t *resp, size_t resp_cap);

/** Encode the §7.2 GET_PERSONALITY_MAP: role(DONGLE) | personality(DONGLE) |
 *  proto_major | ns_count | ns_count x {ns, u16 verb_mask} | u32 hw_caps |
 *  u32 function_bits | u64 cluster_id (0: a dongle is in no cluster) |
 *  u8 uid_len | uid[] (the append-only tail, universal device model §3.4).
 *  role = DONGLE is the byte the app branches on. The DONGLE mask lists
 *  ENTER_BOOTLOADER only when @p self can_enter_bootloader. @return bytes
 *  written, or REMAPPR_RP_ENOSPC. */
int remappr_dongle_self_personality(const struct remappr_dongle_self *self,
				    uint8_t *resp, size_t resp_cap);

/** Encode the §7.4 GET_LIMITS reply (frame/chunk/pipelining figures, and
 *  max_config_bytes from @p self). @p max_outstanding is the depth of the
 *  caller's inbound host-request queue (the app passes
 *  REMAPPR_CONTROL_MAX_OUTSTANDING); it is advertised capped at
 *  REMAPPR_HUB_PENDING_MAX — advertising more than the queue holds let a host
 *  pipelining to the limit lose requests silently. @return 16 (incl. the 4-byte
 *  §7.4 feature bitmask), or REMAPPR_RP_ENOSPC if @p resp_cap < 16. */
int remappr_dongle_self_limits(const struct remappr_dongle_self *self,
			       uint8_t max_outstanding, uint8_t *resp,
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
