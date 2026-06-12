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
};

/** Out-parameters for one hub call. Valid per the returned action bits. */
struct remappr_hub_out {
	uint8_t  kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	struct remappr_radio_mouse mouse;
	uint16_t consumer;
	uint8_t  system;
	uint8_t  tx_pipe;
	uint8_t  tx[REMAPPR_RADIO_PAIR_MAX + REMAPPR_RADIO_HDR_LEN];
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
	uint8_t  ltk[REMAPPR_RADIO_LTK_LEN];
	struct remappr_session session;
	bool     session_up;
	/* Per-pipe input state for the merged HID outputs. */
	uint8_t  kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	bool     kbd_any;
	/* Beacon ACK bookkeeping: traffic seen since the last beacon. */
	bool     acked;
};

struct remappr_hub {
	struct remappr_hub_config cfg;
	struct remappr_hub_pipe pipe[REMAPPR_RADIO_MAX_DEVICES + 1]; /**< [1..7] */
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

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DONGLE_HUB_H_ */
