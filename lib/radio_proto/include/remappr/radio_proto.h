/*
 * Remappr 2.4 GHz radio wire codec + link-layer logic (architecture plan
 * §15/§16). Pure C, no Zephyr dependency, fully bounds-checked — the
 * native_sim-tested core under the radio_link backends (§13), the dongle ESB
 * hub and the radio coprocessor's 2.4G personality.
 *
 * What lives here (and what does not):
 *
 *   - uplink packet codec   device -> dongle frames on bonded pipes 1..7
 *   - sync-beacon codec     dongle -> broadcast: hop map + ACK bitmap + epoch
 *   - TDMA slot math        the 125 µs tick grid: who may transmit when (§15)
 *   - keyboard TX policy    k-repeats on change + keepalive when idle (§15)
 *   - dongle HID failsafe   silent device => all-keys-up after ~100 ms (§15)
 *   - channel management    per-channel PER stats + user-triggered map change (§16)
 *
 * Crypto is NOT here: the §17 pairing/session layer (M7.2) encrypts payloads
 * and fills the MIC in place. This codec only lays out the bytes and reserves
 * the MIC field; remappr_radio_parse() does bounds checks, never authenticity.
 * ESB hardware provides framing, addressing (pipes) and CRC, so unlike the
 * node bus there is no COBS/CRC layer — a "frame" here is the ESB payload.
 *
 * Serialization rule (§12 applies bus-wide): wire formats are byte-layout
 * specs, little-endian, written/read field-by-field. Structs are NEVER cast
 * or memcpy'd to the wire. Decoded structs are host representations only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RADIO_PROTO_H_
#define REMAPPR_RADIO_PROTO_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- protocol version (negotiated at pairing, NEVER per-packet, §15) ------ */

/** 2.4 GHz wire-protocol version this build speaks. Bump on any wire change;
 *  the pairing exchange (§17, M7.2) advertises [min, max] and negotiates —
 *  re-sending a version byte 8000×/s was explicitly trimmed from the packet. */
#define REMAPPR_RADIO_PROTO_VERSION 1

/* ---- ESB pipe map (§15) --------------------------------------------------- */

/** Pairing/discovery pipe — contention, unbonded devices only. */
#define REMAPPR_RADIO_PIPE_PAIRING 0U
/** Bonded-device pipes 1..7 — 7 simultaneous bonds max (documented limit). */
#define REMAPPR_RADIO_PIPE_FIRST   1U
#define REMAPPR_RADIO_PIPE_LAST    7U
#define REMAPPR_RADIO_MAX_DEVICES  7U

/*
 * Well-known pairing/beacon ESB address (base 0 + prefix 0): unbonded devices
 * transmit PAIR_REQ to it, and the dongle broadcasts the sync beacon from it,
 * so every device — bonded or not — listens on this address between its own
 * slots. Bonded pipes 1..7 use a per-dongle base 1 + prefixes handed out in
 * PAIR_RSP (§17).
 *
 * Config-driven RF identity (universal-config mandate): the value comes from
 * CONFIG_REMAPPR_RADIO_PAIR_ADDR_{BASE,PREFIX} (lib/radio_proto/Kconfig), shared
 * by the device PHY and the dongle hub so both ends agree. The literal fallbacks
 * below — reproducing the original frozen wire constants byte-for-byte — apply
 * only to builds without the radio Kconfig (e.g. native_sim codec tests).
 */
#if defined(CONFIG_REMAPPR_RADIO_PAIR_ADDR_BASE)
#define REMAPPR_RADIO_PAIR_ADDR_BASE_U32 CONFIG_REMAPPR_RADIO_PAIR_ADDR_BASE
#else
#define REMAPPR_RADIO_PAIR_ADDR_BASE_U32 0x524D5052U /* "RMPR" */
#endif
#define REMAPPR_RADIO_PAIR_ADDR_BASE                                            \
	{(uint8_t)((REMAPPR_RADIO_PAIR_ADDR_BASE_U32 >> 24) & 0xFFU),           \
	 (uint8_t)((REMAPPR_RADIO_PAIR_ADDR_BASE_U32 >> 16) & 0xFFU),           \
	 (uint8_t)((REMAPPR_RADIO_PAIR_ADDR_BASE_U32 >> 8) & 0xFFU),            \
	 (uint8_t)(REMAPPR_RADIO_PAIR_ADDR_BASE_U32 & 0xFFU)}

#if defined(CONFIG_REMAPPR_RADIO_PAIR_ADDR_PREFIX)
#define REMAPPR_RADIO_PAIR_ADDR_PREFIX ((uint8_t)CONFIG_REMAPPR_RADIO_PAIR_ADDR_PREFIX)
#else
#define REMAPPR_RADIO_PAIR_ADDR_PREFIX 0x70U
#endif

/** Device types a dongle accepts at pairing (§15). Frozen wire constants. */
enum remappr_radio_device_type {
	REMAPPR_RADIO_DEV_NONE        = 0x00,
	REMAPPR_RADIO_DEV_KEYBOARD    = 0x01,
	REMAPPR_RADIO_DEV_MOUSE       = 0x02,
	REMAPPR_RADIO_DEV_CONFIG_TOOL = 0x03,
	/* A gamepad or flight stick (input-layout plan §4); over the radio it
	 * sends REMAPPR_RADIO_REPORT_GAMEPAD (plan §7). */
	REMAPPR_RADIO_DEV_JOYSTICK    = 0x04,
};

/* ---- return codes --------------------------------------------------------- */

enum remappr_radio_proto_err {
	REMAPPR_RP_OK        = 0,
	REMAPPR_RP_EINVAL    = -1, /* NULL arg or malformed field */
	REMAPPR_RP_ENOSPC    = -2, /* destination buffer too small */
	REMAPPR_RP_ETOOSHORT = -3, /* fewer bytes than the layout needs */
	REMAPPR_RP_ETOOLONG  = -4, /* payload exceeds the cap */
	REMAPPR_RP_EBADTYPE  = -5, /* unknown report/frame type */
};

/* ==========================================================================
 * Uplink packet (device -> dongle, bonded pipes 1..7), §15
 * ==========================================================================
 * { report_type u8 | seq u8 | payload … | MIC }
 *
 * - device identity is the ESB pipe — not re-sent in the packet
 * - variable length — no fixed 32 B padding
 * - no software CRC — ESB hardware CRC + the MIC already cover integrity
 * - MIC size is per-class (§17): 4 B on the input latency path, 16 B on
 *   control, 0 on pairing (TOFU key exchange authenticates later)
 *
 * seq is the LOW BYTE of the §17 session counter, stamped by
 * remappr_session_seal() — one fresh counter value per TRANSMISSION (the k
 * repeats of one keyboard state are k separate seals). The receiver rebuilds
 * the full counter from it; the strictly-increasing replay rule then both
 * de-duplicates ESB-level retransmits and authenticates ordering. The value
 * passed to remappr_radio_build() is a placeholder until sealed.
 */

/** Uplink report types. Frozen wire constants — append only, never renumber. */
enum remappr_radio_report {
	REMAPPR_RADIO_REPORT_NONE      = 0x00,
	/** Full keyboard state: modifier byte + NKRO bitmap (16 B). Any received
	 *  packet fully resyncs the dongle — lost packets cost nothing once a
	 *  newer one lands (§15 reliability model). */
	REMAPPR_RADIO_REPORT_KBD_STATE = 0x01,
	/** Mouse deltas — lost deltas are absorbed by the next frame. */
	REMAPPR_RADIO_REPORT_MOUSE     = 0x02,
	/** Consumer-control usage (u16), full-state (0 = released). */
	REMAPPR_RADIO_REPORT_CONSUMER  = 0x03,
	/** System-control usage (u8), full-state (0 = released). */
	REMAPPR_RADIO_REPORT_SYSTEM    = 0x04,
	/** Control-protocol fragment (opaque to this layer), ACKed in the
	 *  contention slot, 16 B MIC. */
	REMAPPR_RADIO_REPORT_CTRL      = 0x05,
	/** Pairing handshake (§17, payload defined by M7.2 crypto), pipe 0. */
	REMAPPR_RADIO_REPORT_PAIR      = 0x06,
	/** Bond-revocation notice, dongle->node downlink (§17 re-pair fast-path):
	 *  the dongle forgot this node (host CLEAR/FORGET) and tells it to drop its
	 *  bond and re-arm immediately instead of waiting for resume failures. Empty
	 *  payload, SEALED with the live session (16 B MIC) so only the real dongle
	 *  can issue it — a spoofed REVOKE fails the MIC and is ignored. */
	REMAPPR_RADIO_REPORT_REVOKE    = 0x07,
	/** §16 bad-channel report, node->dongle uplink (adaptive hop map). Payload
	 *  is one RF channel byte the node's PTX repeatedly failed to get ACKed on
	 *  (Wi-Fi interference). Only the node can observe an uplink loss — the
	 *  dongle's PRX simply receives nothing — so the node forwards the failed
	 *  channel; the dongle records it as a fail sample (remappr_chanmap_record);
	 *  a channel whose window crosses the fail threshold reads as bad, and a
	 *  user CHANGE_CHANNELS replaces it. Input-class 4 B MIC (rides the live session,
	 *  so a spoofed report can't poison the map). An older dongle that predates
	 *  this type drops it as unknown (append-only enum) — the map just stays
	 *  static, i.e. today's behaviour. */
	REMAPPR_RADIO_REPORT_CHAN_FAIL = 0x08,
	/** §5 live role report, node->dongle uplink. Payload is the node's
	 *  election-role byte (enum remappr_node_role low byte). PAIR_REQ v3
	 *  seeds the dongle roster at bond time; this keeps it live across
	 *  node-bus elections/handovers (remappr_hub_node_set_role). Sent when
	 *  the role changes and re-sent on session resume — full-state, so a
	 *  lost report is repaired by the next one. Input-class 4 B MIC. An
	 *  older dongle drops it as unknown (append-only enum) — the roster
	 *  just stays pair-time-static, i.e. today's behaviour. */
	REMAPPR_RADIO_REPORT_ROLE      = 0x09,
	/** §5.9 battery report, node->dongle uplink. Payload is the node's
	 *  state-of-charge (0..100, or REMAPPR_BATTERY_SOC_UNKNOWN = 0xFF).
	 *  Fills the node directory's battery_soc, which LIST_NODES /
	 *  GET_NODE_INFO already carry (remappr_hub_node_set_battery) — before
	 *  this the dongle had no way to learn it and always reported 0.
	 *  Re-sent periodically (not only on change) — full-state, so a lost
	 *  report, or a dongle that restarted and forgot, is repaired by the
	 *  next one without any resume handshake. Lowest
	 *  priority uplink (below ROLE): a deferred report is never wrong, only
	 *  stale. Input-class 4 B MIC. An older dongle drops it as unknown
	 *  (append-only enum) — the directory just keeps reporting 0, i.e.
	 *  today's behaviour.
	 *  Since 2026-10-23 the payload is {u8 soc, u8 flags} (flags bit0 =
	 *  REMAPPR_BATTERY_FLAG_CHARGING); a dongle takes 1 or 2 bytes, but one
	 *  from before that refuses the 2-byte form, so update the dongle with
	 *  its nodes. */
	REMAPPR_RADIO_REPORT_BATTERY   = 0x0A,
	/** Gamepad / flight-stick state (input-layout plan §7), node->dongle
	 *  uplink: the joystick's USB gamepad report verbatim
	 *  (REMAPPR_RADIO_GAMEPAD_PAYLOAD), which the dongle hands to its gamepad
	 *  interface unchanged. Full-state like KBD_STATE: the node re-sends its
	 *  newest state, freshly sealed, until one is ACKed, so a lost frame is
	 *  repaired and a stick let go never stays deflected. Input-class 4 B
	 *  MIC. An older dongle drops it as unknown (append-only enum). */
	REMAPPR_RADIO_REPORT_GAMEPAD   = 0x0B,
	/** Keyboard usages 0x78..0xA7 (International, LANG, keypad comma,
	 *  keyboard-page Mute/Volume) that the frozen 16-byte KBD_STATE bitmap
	 *  cannot hold: the remaining REMAPPR_RADIO_KBD_EXT_PAYLOAD bytes of the
	 *  NKRO bitmap, full-state. Sent when it changes and re-sent, freshly
	 *  sealed, until ACKed (like GAMEPAD). The dongle ORs it into its NKRO
	 *  report. Input-class 4 B MIC. An older dongle drops it as unknown
	 *  (append-only enum) — those keys stay silent there, as before. */
	REMAPPR_RADIO_REPORT_KBD_EXT   = 0x0C,
	/** ESB peer link POLL (docs/plans/universal-device-model.md §8.4), follower ->
	 *  hub: the follower's send time (u32 LE µs, its node-bus clock). It
	 *  collects the hub's next ACK payload and asks for the time echo.
	 *  Input-class 4 B MIC. Only peer images (CONFIG_REMAPPR_PEER_LINK) parse
	 *  it; a dongle drops it as unknown. */
	REMAPPR_RADIO_REPORT_POLL      = 0x0D,
};

#define REMAPPR_RADIO_HDR_LEN      2U
#define REMAPPR_RADIO_MIC_INPUT    4U  /**< KBD/MOUSE/CONSUMER/SYSTEM/GAMEPAD (§17) */
#define REMAPPR_RADIO_MIC_CTRL     16U /**< CTRL (§17) */
#define REMAPPR_RADIO_MIC_PAIR     0U  /**< PAIR — TOFU, authenticated later */

/** Fixed payload sizes per report type (CTRL/PAIR are variable). */
#define REMAPPR_RADIO_KBD_PAYLOAD      16U /**< [modifiers][15 B NKRO bitmap] */
#define REMAPPR_RADIO_MOUSE_PAYLOAD    7U
#define REMAPPR_RADIO_CONSUMER_PAYLOAD 2U
#define REMAPPR_RADIO_SYSTEM_PAYLOAD   1U
#define REMAPPR_RADIO_CHAN_FAIL_PAYLOAD 1U /**< §16 failed RF channel byte */
#define REMAPPR_RADIO_ROLE_PAYLOAD      1U /**< §5 election-role byte */
#define REMAPPR_RADIO_BATTERY_PAYLOAD   2U /**< §5.9 {state-of-charge, flags} */
#define REMAPPR_RADIO_BATTERY_PAYLOAD_MIN 1U /**< the older form: charge only */
/** [buttons u32 LE][hat u8][6 x axis i16 LE: X Y Z Rx Ry Rz] — the USB
 *  gamepad report (remappr_joy_report_encode()), carried verbatim. */
#define REMAPPR_RADIO_GAMEPAD_PAYLOAD   17U
#define REMAPPR_RADIO_GAMEPAD_HAT_CENTRED 8U /**< hat value for "no direction" */
/** KBD_EXT: NKRO bitmap bytes 15..20 (usages 0x78..0xA7). */
#define REMAPPR_RADIO_KBD_EXT_PAYLOAD   6U
#define REMAPPR_RADIO_POLL_PAYLOAD      4U /**< u32 LE follower send time */
/** Initialiser for the neutral gamepad payload: no buttons, hat centred,
 *  every axis at 0. What the dongle drives when the joystick's link drops.
 *  Lists all 17 bytes, so an unsized array takes the full payload size. */
#define REMAPPR_RADIO_GAMEPAD_NEUTRAL                                        \
	{ 0U, 0U, 0U, 0U, REMAPPR_RADIO_GAMEPAD_HAT_CENTRED,                 \
	  0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U }
/** ESB peer images (docs/plans/universal-device-model.md §8.4): KBD_STATE, KBD_EXT,
 *  MOUSE, CONSUMER and SYSTEM carry a trailing u16 LE capture age, µs from the
 *  input reaching the radio to its TX, saturated at UINT16_MAX. Both ends of a
 *  peer link are peer images; a dongle never sees one, so its wire is unchanged. */
#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
#define REMAPPR_RADIO_PEER_AGE_LEN      2U
#else
#define REMAPPR_RADIO_PEER_AGE_LEN      0U
#endif
/** True for the reports that end with the peer capture age. */
static inline bool remappr_radio_peer_aged(uint8_t report)
{
	return REMAPPR_RADIO_PEER_AGE_LEN != 0U &&
	       (report == REMAPPR_RADIO_REPORT_KBD_STATE || report == REMAPPR_RADIO_REPORT_KBD_EXT ||
		report == REMAPPR_RADIO_REPORT_MOUSE || report == REMAPPR_RADIO_REPORT_CONSUMER ||
		report == REMAPPR_RADIO_REPORT_SYSTEM);
}
/** Variable-payload caps (fit ESB DPL on every supported PHY). */
#define REMAPPR_RADIO_CTRL_MAX         64U
#define REMAPPR_RADIO_PAIR_MAX         48U

/** Worst-case uplink packet (CTRL: hdr + 64 + 16-byte MIC). */
#define REMAPPR_RADIO_PKT_MAX \
	(REMAPPR_RADIO_HDR_LEN + REMAPPR_RADIO_CTRL_MAX + REMAPPR_RADIO_MIC_CTRL)

/** MIC length for @p report (enum remappr_radio_report).
 *  @return the MIC size in bytes, or REMAPPR_RP_EBADTYPE. */
int remappr_radio_mic_len(uint8_t report);

/** Parsed view of an uplink packet — offsets INTO the caller's buffer, no
 *  copy, no decrypt. Host representation only. */
struct remappr_radio_view {
	uint8_t  report;      /**< enum remappr_radio_report */
	uint8_t  seq;
	uint16_t payload_off; /**< offset of the (possibly encrypted) payload */
	uint16_t payload_len;
	uint16_t mic_off;     /**< offset of the MIC (mic_len from the type) */
};

/**
 * Bounds-check and split a received uplink packet. Validates the report type,
 * that fixed-payload types carry exactly their size, and that variable types
 * fit their cap. Performs NO authenticity check — callers must verify the MIC
 * via the §17 session before trusting the payload.
 * @return REMAPPR_RP_OK or negative err.
 */
int remappr_radio_parse(const uint8_t *pkt, size_t len,
			struct remappr_radio_view *view);

/**
 * Lay out an uplink packet: header + plaintext payload + zeroed MIC. The §17
 * session layer then encrypts the payload and fills the MIC in place (the
 * returned @p view gives it the offsets). @p payload may be NULL iff
 * @p payload_len is 0. @p view may be NULL.
 * @return total packet length (>0) or negative err.
 */
int remappr_radio_build(uint8_t report, uint8_t seq,
			const uint8_t *payload, size_t payload_len,
			uint8_t *out, size_t out_cap,
			struct remappr_radio_view *view);

/* ---- typed payload codecs ------------------------------------------------- */

/** Decoded mouse report. Host representation — not the wire layout. */
struct remappr_radio_mouse {
	uint8_t buttons;
	int16_t dx;          /**< 16-bit X/Y (§15 dongle output) */
	int16_t dy;
	int8_t  wheel;
	int8_t  hwheel;
};

/** Serialize @p m into the 7-byte mouse payload @p out. */
int remappr_radio_mouse_encode(const struct remappr_radio_mouse *m,
			       uint8_t out[REMAPPR_RADIO_MOUSE_PAYLOAD]);

/** Deserialize a 7-byte mouse payload @p in into @p m. */
int remappr_radio_mouse_decode(const uint8_t in[REMAPPR_RADIO_MOUSE_PAYLOAD],
			       struct remappr_radio_mouse *m);

/*
 * The keyboard payload is byte-identical to the NKRO report built by
 * lib/hid_report (remappr_kbd_build_nkro(): [modifiers][15-byte bitmap]) —
 * pass that buffer straight to remappr_radio_build(). No re-encoding, and the
 * dongle replays it into its own NKRO interface unchanged.
 */

/* ==========================================================================
 * Sync beacon (dongle -> broadcast), §15/§16
 * ==========================================================================
 * { type u8 = 0x80 | flags u8 | epoch_us u32 | map_gen u8 | ch_count u8 |
 *   channels[ch_count] u8 | ack_bitmap u8 }
 *
 * Sent every beacon period (~4 ms). Devices never negotiate channels — they
 * follow the beacon's map (§16). The beacon is PLAINTEXT by design: it
 * carries no secrets (hop map, ACK bits, a clock) and every bonded device
 * must read it before it has a slot to speak in. Spoofing it is at worst a
 * jam, which raw RF interference achieves anyway (§17 trust model).
 *
 * ack_bitmap bit N (N = 1..7): the dongle's session for pipe N accepted a
 * frame within the last REMAPPR_RADIO_ACK_HOLD_PERIODS beacons. A frame that
 * reaches the radio (and is HW-ACKed) but not a session — the dongle dropped
 * the session on the §17 abuse limit — leaves it clear, so a device that keeps
 * getting HW ACKs without its bit resumes its session (lib/radio_link).
 */

/** Beacons an accepted frame keeps its pipe's ack_bitmap bit set. A device
 *  often misses the beacon right after its own uplink (its radio is just back
 *  from transmitting), so the bit outlives that one beacon. */
#define REMAPPR_RADIO_ACK_HOLD_PERIODS 8U

#define REMAPPR_RADIO_BEACON_TYPE 0x80U

/** Beacon flags. */
enum remappr_radio_beacon_flags {
	/** Pairing window open — pipe 0 will be serviced this period (§17). */
	REMAPPR_RADIO_BEACON_PAIR_OPEN = 1u << 0,
};

#define REMAPPR_RADIO_HOP_MIN 8U  /**< hop table bounds (§16) */
#define REMAPPR_RADIO_HOP_MAX 16U

/**
 * §16 channel dwell: the radio holds each hop-map entry for this many §15 TDMA
 * periods before advancing, and the dongle transmits its sync beacon once per
 * dwell (at the dwell's first period). This MUST match on the device and the
 * dongle — it is the shared hop schedule, not a per-build knob. It exists
 * because the dongle's PTX↔PRX beacon flip is a full ESB re-init that deafens
 * the receiver if done every 8 ms period (HW-confirmed on nRF52840); dwelling
 * for several periods cuts the re-init rate AND lets the dongle simply hold the
 * channel between beacons while the device predicts the same channel from the
 * map + epoch. 4 periods = a 32 ms dwell at the 8 ms tier, well inside the
 * device's beacon-loss supervision.
 */
#define REMAPPR_RADIO_HOP_PERIODS 4U

/** Fixed beacon bytes around the variable channel list. */
#define REMAPPR_RADIO_BEACON_WIRE_MIN (9U + REMAPPR_RADIO_HOP_MIN)
#define REMAPPR_RADIO_BEACON_WIRE_MAX (9U + REMAPPR_RADIO_HOP_MAX)

/** Decoded sync beacon. Host representation — not the wire layout. */
struct remappr_radio_beacon {
	uint8_t  flags;       /**< OR of enum remappr_radio_beacon_flags */
	uint32_t epoch_us;    /**< dongle TDMA clock, µs, wraps */
	uint8_t  map_gen;     /**< channel-map generation (bumps on hop, §16) */
	uint8_t  ch_count;    /**< REMAPPR_RADIO_HOP_MIN..MAX */
	uint8_t  channels[REMAPPR_RADIO_HOP_MAX]; /**< RF channel numbers */
	uint8_t  ack_bitmap;  /**< bit N = pipe N's session took a frame (N=1..7) */
};

/** Serialize @p b into @p out. @return beacon length (>0) or negative err. */
int remappr_radio_beacon_encode(const struct remappr_radio_beacon *b,
				uint8_t *out, size_t out_cap);

/** Deserialize a received beacon (@p in, @p len) into @p b. */
int remappr_radio_beacon_decode(const uint8_t *in, size_t len,
				struct remappr_radio_beacon *b);

/* ==========================================================================
 * TDMA slot grid (§15)
 * ==========================================================================
 * The dongle owns the clock. The beacon period is a grid of 125 µs ticks:
 *
 *   tick 0:                       sync beacon
 *   every kbd_every-th tick,
 *     phase kbd_phase:            keyboard sub-slot
 *   last tick of the period:      contention (pairing + control)
 *   every other tick:             mouse
 *
 * Defaults (4 ms period = 32 ticks, kbd_every 8, kbd_phase 6):
 *   tick   0:               beacon
 *   ticks  6, 14, 22, 30:   keyboard (1 ms cadence -> worst wait ≈1.2 ms)
 *   tick  31:               contention
 *   remaining 26 ticks:     mouse (8 kHz grid minus the stolen ticks,
 *                           worst wait ≈0.3 ms — the §10 budget numbers)
 *
 * Airtime honesty (§15): a ~28 B frame is ≈56 µs at 4 Mbps — fits a 125 µs
 * tick with ACK + margin — but ≈112 µs at 2 Mbps (nRF52840), which leaves no
 * margin. 2 Mbps-class radios are therefore CAPPED AT 4 kHz: the glue runs
 * the same grid with tick_us = 250.
 */

/** Slot owners on the tick grid. */
enum remappr_tdma_owner {
	REMAPPR_TDMA_BEACON = 0,
	REMAPPR_TDMA_MOUSE,
	REMAPPR_TDMA_KEYBOARD,
	REMAPPR_TDMA_CONTENTION,
};

/** Grid parameters (injected, const for the session's lifetime). */
struct remappr_tdma_config {
	uint32_t tick_us;     /**< 125 (4 Mbps PHY) / 250 (2 Mbps cap, §15) */
	uint8_t  ticks;       /**< ticks per beacon period (default 32) */
	uint8_t  kbd_every;   /**< keyboard tick cadence (default 8) */
	uint8_t  kbd_phase;   /**< keyboard tick phase   (default 6) */
};

/** The §15 default grid: 125 µs × 32 = 4 ms period, keyboard every 1 ms. */
extern const struct remappr_tdma_config remappr_tdma_default;

/** Validate a grid: nonzero tick, >= 4 ticks, kbd_phase < kbd_every <= ticks,
 *  and the kbd phase colliding with neither the beacon nor contention tick. */
int remappr_tdma_validate(const struct remappr_tdma_config *cfg);

/** Beacon-period length in µs. */
uint32_t remappr_tdma_period_us(const struct remappr_tdma_config *cfg);

/** Owner of @p tick (0-based index into the period). */
enum remappr_tdma_owner remappr_tdma_owner_of(const struct remappr_tdma_config *cfg,
					      uint8_t tick);

/**
 * Start time (µs on the dongle epoch clock) of the next slot owned by
 * @p owner at or after @p now_us.
 *
 * Clock contract: the grid's phase is epoch zero, and the u32 µs clock is
 * NOT wrap-safe here (2^32 is not a period multiple, so the phase would jump
 * at rollover). This never bites in practice because devices re-anchor on
 * every received beacon (epoch_us is in the beacon, 4 ms cadence) and the
 * dongle glue re-zeroes its epoch at a period boundary before 2^32 µs
 * (~71 min) — both sides only ever ask about slots a few periods ahead.
 * @return the slot start via @p slot_us. REMAPPR_RP_OK or negative err.
 */
int remappr_tdma_next_slot(const struct remappr_tdma_config *cfg,
			   enum remappr_tdma_owner owner,
			   uint32_t now_us, uint32_t *slot_us);

/**
 * remappr_tdma_next_slot() minus the per-call argument checks, for the
 * per-slot hot path: @p cfg MUST already have passed remappr_tdma_validate()
 * (the link core validates its grid once at init) and @p slot_us must be
 * non-NULL. Same clock contract and result. @return REMAPPR_RP_OK.
 */
int remappr_tdma_next_slot_prevalidated(const struct remappr_tdma_config *cfg,
					enum remappr_tdma_owner owner,
					uint32_t now_us, uint32_t *slot_us);

/* ==========================================================================
 * Keyboard TX policy (device side), §15
 * ==========================================================================
 * Full-state frames make retransmission cheap: on any state change send the
 * frame k times (default 3) in consecutive owned slots, then fall back to a
 * keepalive cadence (default 125 Hz) so the dongle's failsafe (below) can
 * tell "idle" from "dead". Pure logic with injected time — the glue asks
 * "due?" when its TDMA slot comes up and reports each actual send.
 *
 * This policy owns only the WHEN. The packet's seq byte is the §17 session
 * counter's low byte, stamped by remappr_session_seal() per transmission —
 * repeats and keepalives are separate seals (full-state frames make the
 * redundancy harmless; the replay rule de-duplicates).
 */

#define REMAPPR_RADIO_KBD_REPEATS_DEFAULT   3U
/*
 * Idle keepalive cadence. Each device uplink is a full ESB PTX flip
 * (esb_disable/esb_init), and flipping ~125x/s deafens the device's own PRX
 * (the same re-init cost that gates the dongle beacon, §16) — it then misses
 * sync beacons and the link flaps. Keep idle keepalives well under that rate
 * (25 Hz) while staying safely inside the dongle's 100 ms failsafe (so a single
 * dropped keepalive does not release held keys). Real key changes are sent
 * immediately and are not gated by this — it only bounds the idle liveness TX.
 */
#define REMAPPR_RADIO_KEEPALIVE_US_DEFAULT  40000U /* 25 Hz */
/*
 * Keepalive ceiling while any input is HELD (a key, a mouse button, a media
 * key, a gamepad button). One idle keepalive per 40 ms against the dongle's
 * 100 ms failsafe means two lost frames in a row release a held key — and the
 * idle link loses that many about once a second. Released input makes the
 * failsafe harmless (it releases nothing), so only held input pays for the
 * faster cadence: four keepalives must then be lost in a row. The configured
 * keepalive still applies when it is shorter.
 */
#define REMAPPR_RADIO_KEEPALIVE_HELD_US_MAX 20000U /* 50 Hz */

struct remappr_kbd_tx_config {
	uint8_t  repeats;      /**< sends per state change (k, >= 1) */
	uint32_t keepalive_us; /**< idle re-send period */
};

struct remappr_kbd_tx {
	const struct remappr_kbd_tx_config *cfg;
	uint8_t  pending;      /**< sends still owed for the current state */
	uint32_t last_tx_us;
	bool     ever_sent;
	bool     held;         /**< some input is down: the shorter keepalive */
	/** > 0 while a relayed exchange is open (link speed plan S2): the
	 *  keepalive shortens to this, so the dongle's ACK-payload downlinks
	 *  ride frequent uplinks. Set by the link core. */
	uint32_t poll_us;
};

/** Initialize the policy; the first state change starts the traffic. */
void remappr_kbd_tx_init(struct remappr_kbd_tx *t,
			 const struct remappr_kbd_tx_config *cfg);

/** Key state changed: arm k sends of the new full state. */
void remappr_kbd_tx_change(struct remappr_kbd_tx *t);

/** Should the glue transmit in the slot starting at @p now_us? True while
 *  change-repeats are owed, or once the keepalive period has elapsed. */
bool remappr_kbd_tx_due(const struct remappr_kbd_tx *t, uint32_t now_us);

/** Record an actual transmission at @p now_us. */
void remappr_kbd_tx_sent(struct remappr_kbd_tx *t, uint32_t now_us);

/** Tell the policy whether any input is currently held (see
 *  REMAPPR_RADIO_KEEPALIVE_HELD_US_MAX). */
void remappr_kbd_tx_set_held(struct remappr_kbd_tx *t, bool held);

/** The keepalive period in force: the configured one, capped at
 *  REMAPPR_RADIO_KEEPALIVE_HELD_US_MAX while input is held. */
uint32_t remappr_kbd_tx_keepalive_us(const struct remappr_kbd_tx *t);

/* ==========================================================================
 * Dongle HID failsafe, §15
 * ==========================================================================
 * If a bonded device goes silent for ~100 ms the dongle must report all keys
 * up for it — a dead radio link must never leave a stuck key on screen. Pure
 * per-pipe timers; the glue feeds RX timestamps and polls each beacon period.
 */

#define REMAPPR_RADIO_FAILSAFE_US_DEFAULT 100000U

/*
 * Roster-liveness horizon: how long a bonded node may go silent before the §5.9
 * node directory reports it offline. DELIBERATELY much longer than the HID
 * failsafe: at the 25 Hz idle keepalive cadence, ordinary RF loss opens >100 ms
 * uplink gaps about once a second (HW-measured: the roster online flag flapped
 * ~1/s, 6-8% duty, on a healthy idle link), and a WRITE_CONFIG flash-erase
 * stalls the node's radio ~0.7 s. The HID failsafe MUST stay ~100 ms (a stuck
 * key on screen), but "is this node connected?" answered on that timescale just
 * flickers. 1.5 s rides out both (matches REMAPPR_LINK_CTRL_GRACE_US_DEFAULT's
 * erase-stall reasoning); a genuinely dead node reads offline within it.
 */
#define REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT 1500000U

struct remappr_failsafe {
	uint32_t timeout_us;
	uint32_t roster_live_us;
	uint32_t last_rx_us[REMAPPR_RADIO_MAX_DEVICES + 1]; /**< by pipe, [0] unused */
	uint8_t  alive;   /**< bit N = pipe N has traffic and is not expired */
	/** bit N = pipe N heard within roster_live_us — the §5.9 directory's
	 *  "online" (connectivity view). Slower to trip than alive (HID view). */
	uint8_t  roster;
};

/** Initialize with @p timeout_us (0 = REMAPPR_RADIO_FAILSAFE_US_DEFAULT) and
 *  @p roster_live_us (0 = REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT). */
void remappr_failsafe_init(struct remappr_failsafe *f, uint32_t timeout_us,
			   uint32_t roster_live_us);

/** Change both horizons in place (0 = the default), keeping every pipe's
 *  last-heard time and alive/roster bits, so a running dongle can take a new
 *  config without forgetting which nodes are up. */
void remappr_failsafe_set_timeouts(struct remappr_failsafe *f,
				   uint32_t timeout_us, uint32_t roster_live_us);

/** Record a received frame from @p pipe (1..7) at @p now_us. */
void remappr_failsafe_rx(struct remappr_failsafe *f, uint8_t pipe,
			 uint32_t now_us);

/** A device unbonded/disconnected — stop tracking @p pipe (no release fires). */
void remappr_failsafe_clear(struct remappr_failsafe *f, uint8_t pipe);

/**
 * Advance time. @return a bitmap of pipes that JUST expired (bit N = pipe N)
 * — the glue sends an all-keys-up report for each. A pipe fires once per
 * silence; new traffic re-arms it.
 */
uint8_t remappr_failsafe_tick(struct remappr_failsafe *f, uint32_t now_us);

/* ==========================================================================
 * Channel map (dongle side), §16
 * ==========================================================================
 * The dongle keeps per-channel PER statistics continuously and judges each
 * channel once per window, but never changes the map on its own: every node
 * remembers the map it last heard (fast re-link after a reboot), so the map
 * moves only when the user asks (DONGLE CHANGE_CHANNELS). A change is planned
 * whole, then applied ONE slot at a time (remappr_chanmap_plan_step), each
 * step bumping map_gen; a node that misses one beacon still shares every
 * other channel, hears the next beacon and follows. Devices never negotiate
 * — they follow the beacon.
 *
 * The hop cadence is one channel per REMAPPR_RADIO_HOP_PERIODS-period dwell:
 *   channel = map[ (epoch_us / (period_us * HOP_PERIODS)) % ch_count ]
 * so any device that has the current beacon knows the channel of every
 * future dwell with no per-tick bookkeeping (remappr_chanmap_channel_for()
 * takes that dwell index).
 */

/** 2.4 GHz band: ESB RF channels 0..100 (2400+n MHz). */
#define REMAPPR_RADIO_CHANNEL_MAX 100U

/** PER window: a channel is judged once it has this many results … */
#define REMAPPR_CHANMAP_WINDOW_DEFAULT    64U
/** … and counts as bad (a CHANGE_CHANNELS "bad" plan replaces it) when
 *  failures exceed this percentage. */
#define REMAPPR_CHANMAP_FAIL_PCT_DEFAULT  25U
/** last_fail_pct value of a channel not judged yet (window never filled). */
#define REMAPPR_CHANMAP_NO_VERDICT        0xFFU

/** Default channel seed: the dongle's starting hop map (first
 *  REMAPPR_RADIO_HOP_MIN) then its replacement pool. A board overrides it with
 *  a `remappr,radio-config` channel-seed; nodes scan it after the channels they
 *  remember, so dongle and node builds should agree on it. */
#define REMAPPR_RADIO_CHANNEL_SEED_DEFAULT \
	{ 2, 15, 24, 40, 50, 62, 74, 79, 25, 49, 76, 80, 34, 58, 12, 68 }

struct remappr_chanmap_config {
	uint16_t window;    /**< samples before a verdict (0 = default) */
	uint8_t  fail_pct;  /**< failure %% that triggers a hop (0 = default) */
};

/** Per-map-slot running statistics (windowed, reset after each verdict). */
struct remappr_chan_stats {
	uint16_t ok;
	uint16_t fail;
};

struct remappr_chanmap {
	struct remappr_chanmap_config cfg;
	uint8_t  map[REMAPPR_RADIO_HOP_MAX]; /**< active hop table */
	uint8_t  count;                      /**< REMAPPR_RADIO_HOP_MIN..MAX */
	uint8_t  map_gen;                    /**< mirrors the beacon field */
	struct remappr_chan_stats stats[REMAPPR_RADIO_HOP_MAX];
	/** Failure %% of each slot's last full window, or
	 *  REMAPPR_CHANMAP_NO_VERDICT. */
	uint8_t  last_fail_pct[REMAPPR_RADIO_HOP_MAX];
	/** Planned map (valid while plan_active); plan_step moves map toward it. */
	uint8_t  target[REMAPPR_RADIO_HOP_MAX];
	bool     plan_active;
	/** Candidate pool: allowed channels not currently in the map, best
	 *  first — seeded by the link-up blacklist scan (energy detect, §16). */
	uint8_t  pool[REMAPPR_RADIO_CHANNEL_MAX + 1];
	uint8_t  pool_count;
};

/**
 * Initialize: the first @p map_count entries of @p allowed become the hop
 * map, the rest the replacement pool. @p allowed is the blacklist-scan
 * output, best channel first, no duplicates, each <= REMAPPR_RADIO_CHANNEL_MAX.
 * @p cfg may be NULL for defaults. map_count must be HOP_MIN..HOP_MAX and
 * <= allowed_count.
 * @return REMAPPR_RP_OK or negative err.
 */
int remappr_chanmap_init(struct remappr_chanmap *m,
			 const struct remappr_chanmap_config *cfg,
			 const uint8_t *allowed, size_t allowed_count,
			 uint8_t map_count);

/** Channel in use during hop dwell @p period_index
 *  (= epoch_us / (period_us * REMAPPR_RADIO_HOP_PERIODS)). */
uint8_t remappr_chanmap_channel_for(const struct remappr_chanmap *m,
				    uint32_t period_index);

/**
 * Record one RX/ACK result on @p channel (@p ok = frame received clean).
 * When the channel's window fills, its failure %% is kept in last_fail_pct and
 * the window restarts. The map itself never changes here.
 * @return true when this result closed a window over the failure threshold.
 */
bool remappr_chanmap_record(struct remappr_chanmap *m, uint8_t channel, bool ok);

/**
 * Plan replacing every slot whose last verdict is over the threshold with the
 * next pool channels, best first. Nothing changes until plan_step().
 * @return slots planned (0 = nothing to change, no plan), or
 *         REMAPPR_RP_EINVAL (NULL / a plan already in progress).
 */
int remappr_chanmap_plan_bad(struct remappr_chanmap *m);

/**
 * Plan an explicit map: @p n must equal the current count, every channel must
 * be in the map or the pool, no duplicates. Channels already in the map keep
 * their slot; the new ones fill the slots of the dropped ones, in list order.
 * @return slots planned (0 = same channels, no plan), or REMAPPR_RP_EINVAL.
 */
int remappr_chanmap_plan_list(struct remappr_chanmap *m, const uint8_t *list,
			      size_t n);

/**
 * Apply ONE planned slot: the new channel leaves the pool, the old one goes to
 * the pool's back, the slot's statistics restart and map_gen bumps.
 * @return true if a slot changed; false once the plan is done (plan_active
 *         clears).
 */
bool remappr_chanmap_plan_step(struct remappr_chanmap *m);

/**
 * Restore a saved map + pool (a dongle reboot keeps the map its nodes
 * remember). Accepted only when it holds exactly the channels the map holds now
 * (map + pool as a set) and the same map count.
 * @return REMAPPR_RP_OK or REMAPPR_RP_EINVAL (left unchanged).
 */
int remappr_chanmap_restore(struct remappr_chanmap *m, const uint8_t *map,
			    uint8_t count, uint8_t map_gen,
			    const uint8_t *pool, uint8_t pool_count);

/** Copy the live map into a beacon struct (channels/ch_count/map_gen). */
void remappr_chanmap_fill_beacon(const struct remappr_chanmap *m,
				 struct remappr_radio_beacon *b);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RADIO_PROTO_H_ */
