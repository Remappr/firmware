/*
 * Remappr node-bus WIRE CODEC (split from node_proto.h, Phase F) — framing,
 * CRC and byte-exact (de)serialization for the USART node bus (architecture
 * plan §11/§12). Pure C, no Zephyr dependency, fully bounds-checked: the
 * fuzzable 'wire gate'. Two packet classes share one framing pipeline:
 *
 *   INPUT_EVENT (fast path): 6-byte record, CRC-8/CCITT, fire-and-forget.
 *   CONTROL     (slow path): 14-byte header + payload (<=128), CRC-16/CCITT.
 *
 * On the wire every frame is:  record || CRC  -> COBS  -> 0x00 delimiter.
 * The runtime FSMs/queues that ACT on these packets (join, forward, tx queue)
 * live in node_proto_state.h. Include <remappr/node_proto.h> for both.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_PROTO_MSG_H_
#define REMAPPR_NODE_PROTO_MSG_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/crc.h> /* REMAPPR_CRC{8,16}_SEED + remappr_crc{8,16}_ccitt() */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- frame delimiter ----------------------------------------------------- */

/** COBS frame delimiter (§12). A decoded record never contains this byte once
 *  COBS-encoded, so it unambiguously marks frame boundaries on the wire. */
#define REMAPPR_FRAME_DELIMITER 0x00U

/* The CRC seeds (REMAPPR_CRC{8,16}_SEED) and remappr_crc{8,16}_ccitt() live in
 * <remappr/crc.h> (included above) — shared with lib/spi_link, one source. */

/* ---- packet types (§12) -------------------------------------------------- *
 * CONTROL.type selector. Values are frozen wire constants — append only, never
 * renumber. 0x00 is reserved as "none". The trailing INPUT_* entries have IDs
 * reserved by the plan but are not implemented.
 */
enum remappr_pkt_type {
	REMAPPR_PKT_NONE                = 0x00,
	REMAPPR_PKT_HELLO               = 0x01,
	REMAPPR_PKT_NODE_INFO           = 0x02,
	REMAPPR_PKT_PORT_INFO           = 0x03,
	REMAPPR_PKT_HEARTBEAT           = 0x04,
	REMAPPR_PKT_INPUT_KEY           = 0x05,
	REMAPPR_PKT_INPUT_ENCODER       = 0x06,
	REMAPPR_PKT_INPUT_POINTER       = 0x07,
	REMAPPR_PKT_ROUTE_UPDATE        = 0x08,
	REMAPPR_PKT_TIME_SYNC           = 0x09,
	REMAPPR_PKT_CONFIG_SYNC         = 0x0A,
	REMAPPR_PKT_RGB_SYNC            = 0x0B,
	REMAPPR_PKT_BOOTLOADER_COMMAND  = 0x0C,
	REMAPPR_PKT_ROLE_ANNOUNCE       = 0x0D,
	REMAPPR_PKT_ERROR               = 0x0E,
	REMAPPR_PKT_ACK                 = 0x0F,
	REMAPPR_PKT_STATE_SNAPSHOT      = 0x10,
	REMAPPR_PKT_ELECTION_OFFER      = 0x11,
	REMAPPR_PKT_MAIN_HANDOVER       = 0x12,
	REMAPPR_PKT_HID_LED_STATE       = 0x13,
	REMAPPR_PKT_LAYER_STATE         = 0x14,
	REMAPPR_PKT_PROFILE_STATE       = 0x15,
	REMAPPR_PKT_BATTERY_STATE       = 0x16,
	REMAPPR_PKT_POWER_BUDGET_REQUEST = 0x17,
	REMAPPR_PKT_POWER_BUDGET_GRANT  = 0x18,
	REMAPPR_PKT_CHARGER_STATE       = 0x19,
	REMAPPR_PKT_HAPTIC_TRIGGER      = 0x1A,
	REMAPPR_PKT_DISPLAY_DATA        = 0x1B,
	/* Reserved — IDs allocated, not implemented (§12). */
	REMAPPR_PKT_INPUT_SLIDER        = 0x1C,
	REMAPPR_PKT_INPUT_TOUCH         = 0x1D,
	REMAPPR_PKT_INPUT_JOYSTICK      = 0x1E,
	/** §5 cluster roster snapshot, main → broadcast (see node_roster.h). */
	REMAPPR_PKT_ROSTER_SYNC         = 0x1F,
	/** §8 (N6) node-bus baud renegotiation. REQ carries the proposed baud
	 *  (u32 LE); ACK echoes the accepted baud. Both peers reconfigure their
	 *  USART after the ACK is flushed. Gated by REMAPPR_NODE_CAP_BAUD_SWITCH —
	 *  a peer without the capability never emits or receives these. */
	REMAPPR_PKT_BAUD_SWITCH_REQ     = 0x20,
	REMAPPR_PKT_BAUD_SWITCH_ACK     = 0x21,
	/** §12/§N4c: a relay re-stating a descendant's HELLO upstream, tagged with
	 *  the short-id the main granted it (see struct remappr_node_desc). Sent
	 *  once per relayed join, so the main can identify a node whose own HELLO
	 *  never reached it. Additive: firmware that does not know the type applies
	 *  the generic §11 forwarding verdict, exactly as for any other packet. */
	REMAPPR_PKT_NODE_DESCRIPTOR     = 0x22,
	/** docs/plans/universal-device-model.md §7.3: a RUCP 0xE2 frame relayed between
	 *  cluster members (struct remappr_rucp_relay). Sent broadcast, the real
	 *  target in its header; a peer without REMAPPR_NODE_CAP_RUCP_RELAY
	 *  floods it on and never answers. */
	REMAPPR_PKT_RUCP_RELAY          = 0x23,
	/** Device JSON v2 F7: the cluster key a coordinator made, parent → child,
	 *  sent only on a sealed (encrypted) link and never forwarded. Payload:
	 *  u32 epoch, u8 key[16] (REMAPPR_CLUSTER_KEY_WIRE). */
	REMAPPR_PKT_CLUSTER_KEY         = 0x24,
	/** F7 part 3, any link: a node that cannot check a
	 *  coordinator's MAC (no key, or another one) asks its neighbour with
	 *  an ephemeral X25519 public key (32 B), and the neighbour answers with
	 *  CLUSTER_KEY_SEALED: its own ephemeral public key (32 B), then the
	 *  CLUSTER_KEY payload sealed with AES-128-CCM (20 B + 16 B tag) under
	 *  HKDF(ECDH). Trust on first use, like radio pairing. Never forwarded. */
	REMAPPR_PKT_CLUSTER_KEY_REQ     = 0x25,
	REMAPPR_PKT_CLUSTER_KEY_SEALED  = 0x26,
	/** CLUSTER.FORGET (F7): the coordinator tells a member it was removed,
	 *  parent → child on a sealed link only, never forwarded, no payload. The
	 *  member forgets its cluster key, side and id (and mints a new id). Best
	 *  effort: the coordinator drops the member's bond either way. */
	REMAPPR_PKT_CLUSTER_REMOVED     = 0x27,
	/** docs/plans/universal-device-model.md §9.2: the whole state of one member
	 *  function (a gamepad), member -> coordinator (struct remappr_fn_report).
	 *  Header src = the member's cluster short-id. Sent only to a parent with
	 *  REMAPPR_NODE_CAP_FN_REPORT, one hop at a time: broadcast with hop_limit
	 *  0, so a node that does not know the type never passes it on. */
	REMAPPR_PKT_FN_REPORT           = 0x28,
};

/** REMAPPR_PKT_CLUSTER_KEY payload length: u32 epoch + 16-byte key. */
#define REMAPPR_CLUSTER_KEY_WIRE 20U
/** CLUSTER_KEY_REQ payload: the asking node's X25519 public key. */
#define REMAPPR_CLUSTER_KEY_REQ_WIRE 32U
/** CLUSTER_KEY_SEALED payload: answering node's public key + sealed key + CCM tag. */
#define REMAPPR_CLUSTER_KEY_SEALED_WIRE (32U + REMAPPR_CLUSTER_KEY_WIRE + 16U)

/** INPUT_EVENT kind — the 4-bit type field packed into record byte 0. Distinct
 *  from enum remappr_pkt_type (which selects CONTROL frames). */
enum remappr_input_kind {
	REMAPPR_INPUT_KEY      = 0x0,
	REMAPPR_INPUT_ENCODER  = 0x1,
	REMAPPR_INPUT_POINTER  = 0x2,
	/* A Consumer-page media usage (full 16-bit, 0 = release) carried in
	 * input_id — a follower forwards its resolved consumer key upstream so
	 * the master routes it out the active host link. Append-only wire value;
	 * the 6-byte record layout is unchanged (kind is a 4-bit field). */
	REMAPPR_INPUT_CONSUMER = 0x3,
	/* A Generic-Desktop System Control usage (full 16-bit, 0 = release) carried
	 * in input_id — same shape and rationale as CONSUMER: a follower has no
	 * local host link, so its resolved power/sleep/wake key goes upstream and
	 * the master routes it out the active link. Append-only wire value. */
	REMAPPR_INPUT_SYSCTRL  = 0x4,
	/* A mode-A follower's slider moved (slider cluster proposal A1):
	 * input_id = (u8 position 0..255 << 8) | u8 the follower's slider rank;
	 * `pressed` reserved (0). The position is absolute, so a lost event heals
	 * at the next move. Append-only wire value. */
	REMAPPR_INPUT_SLIDER   = 0x5,
	/* Any-device clusters (docs/plans/universal-device-model.md §9.2, D5). The next
	 * three kinds are sent with `pressed` = 0, so a relay that predates them
	 * does not track them as held keys. They are built with
	 * remappr_input_pair_pack / remappr_input_axis_pack (below).
	 * MOTION: relative pointer motion, input_id = (i8 dx << 8) | (u8)i8 dy,
	 * saturated; the sender carries what did not fit into its next record.
	 * Sent only to a peer with REMAPPR_NODE_CAP_MOTION. Append-only value. */
	REMAPPR_INPUT_MOTION   = 0x6,
	/* SCROLL: input_id = (i8 v << 8) | (u8)i8 h, as MOTION; same cap. */
	REMAPPR_INPUT_SCROLL   = 0x7,
	/* AXIS: input_id = i16 absolute value; the member's resolved report axis
	 * (0..REMAPPR_INPUT_AXIS_RANK_MAX) rides the 3-bit `seq` field, which no
	 * receiver reads. A lost event heals at the next move. Sent only to a
	 * peer with REMAPPR_NODE_CAP_AXES. Append-only value. */
	REMAPPR_INPUT_AXIS     = 0x8,
	/* 0x9..0xF free. */
};

/* ---- return codes -------------------------------------------------------- */

enum remappr_node_proto_err {
	REMAPPR_NP_OK          = 0,
	REMAPPR_NP_EINVAL      = -1, /* NULL arg or malformed field */
	REMAPPR_NP_ENOSPC      = -2, /* destination buffer too small */
	REMAPPR_NP_EBADFRAME   = -3, /* COBS structure invalid */
	REMAPPR_NP_ECRC        = -4, /* CRC mismatch */
	REMAPPR_NP_ETOOSHORT   = -5, /* fewer bytes than the record needs */
	REMAPPR_NP_ETOOLONG    = -6, /* CONTROL payload exceeds the cap */
	REMAPPR_NP_EVERSION    = -7, /* no common protocol version (§36) */
	REMAPPR_NP_EFULL       = -8, /* TX queue full, CONTROL back-pressured */
	REMAPPR_NP_EEMPTY      = -9, /* TX queue empty on pop */
};

/* ==========================================================================
 * COBS framing (Consistent Overhead Byte Stuffing), §12
 * ========================================================================== */

/** Worst-case encoded length (excluding the trailing delimiter) for @p len
 *  decoded bytes: one overhead byte per 254-byte run, plus a leading code. */
size_t remappr_cobs_max_encoded_len(size_t len);

/**
 * COBS-encode @p src into @p dst. Does NOT append the 0x00 delimiter.
 * @return encoded length (>0) or negative enum remappr_node_proto_err.
 */
int remappr_cobs_encode(const uint8_t *src, size_t src_len,
			uint8_t *dst, size_t dst_cap);

/**
 * COBS-decode @p src (a single frame, delimiter already stripped) into @p dst.
 * @return decoded length (>=0) or negative enum remappr_node_proto_err
 *         (EBADFRAME on a malformed code run, ENOSPC if dst is too small).
 */
int remappr_cobs_decode(const uint8_t *src, size_t src_len,
			uint8_t *dst, size_t dst_cap);

/* CRC: remappr_crc8_ccitt()/remappr_crc16_ccitt() are declared in
 * <remappr/crc.h> (included above), shared with lib/spi_link. */

/* ==========================================================================
 * INPUT_EVENT (fast path), §12 — 6-byte record
 * ========================================================================== */

#define REMAPPR_INPUT_EVENT_LEN 6

/** Decoded INPUT_EVENT. Host representation — not the wire layout. */
struct remappr_input_event {
	uint8_t  kind;      /**< enum remappr_input_kind (4 bits on the wire) */
	bool     pressed;   /**< press(1) / release(0) */
	uint8_t  seq;       /**< per-source 3-bit sequence counter */
	uint8_t  src;       /**< source short-ID (assigned at join) */
	uint16_t input_id;  /**< (logical_id << 8) | local_index */
	uint16_t timestamp; /**< 16 µs ticks, wraps; main unwraps vs sync clock */
};

/** Serialize @p ev into the 6-byte wire record @p out. */
int remappr_input_event_encode(const struct remappr_input_event *ev,
			       uint8_t out[REMAPPR_INPUT_EVENT_LEN]);

/** Deserialize a 6-byte wire record @p in into @p ev. */
int remappr_input_event_decode(const uint8_t in[REMAPPR_INPUT_EVENT_LEN],
			       struct remappr_input_event *ev);

/* Maximum on-wire INPUT_EVENT frame (record + CRC-8, COBS-encoded, + delimiter). */
#define REMAPPR_INPUT_EVENT_FRAME_MAX 9

/**
 * Build a complete on-wire INPUT_EVENT frame: record || CRC-8 -> COBS ->
 * delimiter. @return frame length (including the trailing delimiter) or
 * negative err.
 */
int remappr_input_event_frame(const struct remappr_input_event *ev,
			      uint8_t *out, size_t out_cap);

/**
 * Parse a received INPUT_EVENT frame (@p frame, @p len) — COBS-decode, verify
 * CRC-8, deserialize. @p len may include or omit the trailing delimiter.
 * @return REMAPPR_NP_OK or negative err.
 */
int remappr_input_event_deframe(const uint8_t *frame, size_t len,
				struct remappr_input_event *ev);

/**
 * Largest age a mode-A INPUT_EVENT stamp can express: half the 16-bit / 16 µs
 * timestamp range (~524 ms). The other half reads as a stamp slightly AHEAD of
 * the receiver's clock, so a follower stamps "now" rather than a capture time
 * older than this.
 */
#define REMAPPR_INPUT_EVENT_AGE_MAX_US (0x8000U * 16U)

/* pattern-check: skip pure arithmetic helper on the wire timestamp field */
/**
 * Age (µs) of a mode-A INPUT_EVENT stamp: the elapsed time from a follower's
 * 16-bit / 16 µs root-clock @p ts16 (remappr_input_event.timestamp) to the
 * coordinator's current root time @p root_now_us, as an unsigned wrap-around
 * delta — correct while the true span is under REMAPPR_INPUT_EVENT_AGE_MAX_US.
 * A stamp up to that far AHEAD of @p root_now_us is age 0: time-sync carries
 * some error, so a stamp taken just before it arrives can read as just past
 * "now" — as a plain wrap-around delta that was an age of ~1.05 s. A coordinator subtracts the age
 * from its own clock so the engine times a remote key by when it was pressed,
 * not when it arrived. @p ts16 == 0 (unstamped: mode-B or pre-sync) -> 0.
 */
uint32_t remappr_input_event_age_us(uint16_t ts16, uint32_t root_now_us);

/** Highest AXIS rank: it rides the 3-bit `seq` field. */
#define REMAPPR_INPUT_AXIS_RANK_MAX 7U

/**
 * Fill @p ev's kind, `pressed` (0) and input_id as a MOTION or SCROLL record
 * (@p kind) from the accumulated pair @p hi (dx / v) and @p lo (dy / h). Each
 * value saturates to i8 and the part sent is subtracted, so @p hi and @p lo
 * keep the remainder for the next record. src, seq and timestamp are the
 * caller's. @return REMAPPR_NP_OK, or REMAPPR_NP_EINVAL for a NULL argument or
 * another kind.
 */
int remappr_input_pair_pack(uint8_t kind, int32_t *hi, int32_t *lo,
			    struct remappr_input_event *ev);

/** The i8 pair a MOTION or SCROLL @p ev carries (dx, dy / v, h).
 *  @return REMAPPR_NP_OK, or REMAPPR_NP_EINVAL for a NULL argument or another kind. */
int remappr_input_pair_unpack(const struct remappr_input_event *ev, int8_t *hi,
			      int8_t *lo);

/**
 * Fill @p ev's kind, `pressed` (0), seq (the axis @p rank) and input_id (the
 * absolute @p value) as an AXIS record. src and timestamp are the caller's.
 * @return REMAPPR_NP_OK, or REMAPPR_NP_EINVAL for a NULL @p ev or a rank above
 * REMAPPR_INPUT_AXIS_RANK_MAX.
 */
int remappr_input_axis_pack(uint8_t rank, int16_t value,
			    struct remappr_input_event *ev);

/** The axis rank and value an AXIS @p ev carries.
 *  @return REMAPPR_NP_OK, or REMAPPR_NP_EINVAL for a NULL argument or another kind. */
int remappr_input_axis_unpack(const struct remappr_input_event *ev, uint8_t *rank,
			      int16_t *value);

/* ==========================================================================
 * CONTROL (slow path), §12 — 14-byte header + payload + CRC-16
 * ========================================================================== */

#define REMAPPR_CTRL_HEADER_LEN  14
#define REMAPPR_CTRL_MAX_PAYLOAD 128
#define REMAPPR_CTRL_BROADCAST   0xFFFFU

/** Decoded CONTROL header. Host representation — not the wire layout. */
struct remappr_ctrl_header {
	uint16_t len;       /**< payload length, <= REMAPPR_CTRL_MAX_PAYLOAD */
	uint8_t  type;      /**< enum remappr_pkt_type */
	uint8_t  flags;
	uint16_t src;       /**< source node id */
	uint16_t dst;       /**< dest node id (REMAPPR_CTRL_BROADCAST = all) */
	uint8_t  seq;
	uint8_t  hop_limit; /**< 4 bits used */
	uint32_t timestamp; /**< µs domain */
};

/** Serialize the 14-byte CONTROL header @p h into @p out (header only). */
int remappr_ctrl_header_encode(const struct remappr_ctrl_header *h,
			       uint8_t out[REMAPPR_CTRL_HEADER_LEN]);

/** Deserialize a 14-byte CONTROL header @p in into @p h. */
int remappr_ctrl_header_decode(const uint8_t in[REMAPPR_CTRL_HEADER_LEN],
			       struct remappr_ctrl_header *h);

/** Largest pre-framing CONTROL record (header + payload + CRC-16). */
#define REMAPPR_CTRL_RECORD_MAX \
	(REMAPPR_CTRL_HEADER_LEN + REMAPPR_CTRL_MAX_PAYLOAD + 2)

/** Worst-case on-wire CONTROL frame (record -> COBS -> delimiter). */
#define REMAPPR_CTRL_FRAME_MAX \
	(REMAPPR_CTRL_RECORD_MAX + (REMAPPR_CTRL_RECORD_MAX / 254 + 1) + 1)

/**
 * Build a complete CONTROL frame from header @p h and @p payload (@p h->len
 * bytes): header || payload || CRC-16 -> COBS -> delimiter. @p payload may be
 * NULL iff @p h->len is 0. @return frame length (incl. delimiter) or negative err.
 */
int remappr_ctrl_frame(const struct remappr_ctrl_header *h,
		       const uint8_t *payload, uint8_t *out, size_t out_cap);

/**
 * Parse a received CONTROL frame — COBS-decode, verify CRC-16, split header and
 * payload. On success @p out_payload points INTO @p scratch (the decoded record)
 * and @p h->len gives its length. @p scratch must hold >= REMAPPR_CTRL_RECORD_MAX
 * bytes. @return REMAPPR_NP_OK or negative err.
 */
int remappr_ctrl_deframe(const uint8_t *frame, size_t len,
			 uint8_t *scratch, size_t scratch_cap,
			 struct remappr_ctrl_header *h,
			 const uint8_t **out_payload);

// pattern-check: skip record-level half of the existing deframe codec, no new type
/**
 * Parse an already COBS-decoded CONTROL record (@p rec, @p len) — verify CRC-16,
 * split header and payload. The record-level half of remappr_ctrl_deframe(), for
 * a receiver that has decoded the frame once to classify it. On success
 * @p out_payload points INTO @p rec. @return REMAPPR_NP_OK or negative err.
 */
int remappr_ctrl_parse_record(const uint8_t *rec, size_t len,
			      struct remappr_ctrl_header *h,
			      const uint8_t **out_payload);

/* ==========================================================================
 * HELLO payload + protocol-version negotiation, §12/§36
 * ========================================================================== */

/** Node-bus wire-protocol version this build speaks. Bump on any wire change;
 *  HELLO advertises [min, max] and peers negotiate the highest common value. */
#define REMAPPR_NODE_PROTO_VERSION 1

/** Largest hardware UID carried in HELLO (hwinfo device IDs fit in 16 bytes). */
#define REMAPPR_HELLO_UID_MAX 16

/** Fixed part of the HELLO payload, before the variable-length UID. */
#define REMAPPR_HELLO_WIRE_MIN 14

/** §N4c self-describing join: bytes of the geometry tail appended after the UID
 *  when the sender advertises REMAPPR_NODE_CAP_GEOMETRY (see struct remappr_hello). */
#define REMAPPR_HELLO_GEOM_WIRE 6U

/** Slider tail (u8 slider_count) appended after the geometry tail (or the UID
 *  without one) when the sender advertises REMAPPR_NODE_CAP_SLIDERS. */
#define REMAPPR_HELLO_SLIDER_WIRE 1U

/** Cluster tail (docs/plans/universal-device-model.md §9.3), present iff the sender
 *  advertises REMAPPR_NODE_CAP_CLUSTER_ID, after the slider tail: u64
 *  cluster_id, u8 id_source, u32 function_bits, u8 fw_major, fw_minor,
 *  fw_patch. The member's own record: NODE_DESCRIPTOR restates it to the main,
 *  so the coordinator learns every member without a per-entry roster tail. */
#define REMAPPR_HELLO_CLUSTER_WIRE 16U

/** Side tail (u8 side, u8 side_source), present iff the sender advertises
 *  REMAPPR_NODE_CAP_SIDE, after the cluster tail. */
#define REMAPPR_HELLO_SIDE_WIRE 2U

/** Largest HELLO payload: the fixed part, a full UID and every tail. */
#define REMAPPR_HELLO_WIRE_MAX                                                 \
	(REMAPPR_HELLO_WIRE_MIN + REMAPPR_HELLO_UID_MAX + REMAPPR_HELLO_GEOM_WIRE + \
	 REMAPPR_HELLO_SLIDER_WIRE + REMAPPR_HELLO_CLUSTER_WIRE +              \
	 REMAPPR_HELLO_SIDE_WIRE)

/*
 * Node capability bits (HELLO.caps). Append only — the integer VALUES are frozen
 * wire constants. The identifiers carry a REMAPPR_NODE_CAP_ prefix to stay
 * distinct from the board capability model (enum remappr_capability,
 * capabilities.h), which is a different concept and uses REMAPPR_CAP_*; the two
 * now coexist in one translation unit (e.g. the boot path).
 */
enum remappr_node_cap {
	REMAPPR_NODE_CAP_DISPLAY = 1u << 0,
	REMAPPR_NODE_CAP_RGB     = 1u << 1,
	REMAPPR_NODE_CAP_BATTERY = 1u << 2,
	REMAPPR_NODE_CAP_HAPTICS = 1u << 3,
	REMAPPR_NODE_CAP_ENCODER = 1u << 4,
	REMAPPR_NODE_CAP_POINTER = 1u << 5,
	/* §N4b-2: the node appends a {role, term, flags} status tail to its
	 * HEARTBEAT (see REMAPPR_NODE_HB_STATUS_* below). A peer without this bit
	 * sends only the config-ident base, so a reader must gate the tail parse
	 * on it rather than on payload length alone. */
	REMAPPR_NODE_CAP_ROLE_STATUS = 1u << 6,
	/* §5.2 loss-repair: the node periodically emits a STATE_SNAPSHOT of the
	 * held-key set it forwards upstream, and (as coordinator) reconciles a
	 * child's snapshot into that child's pressed-key tracker — pressing a key
	 * the snapshot holds but a lost frame skipped, releasing one held past a
	 * lost release. Both ends gate on the bit; a peer without it neither sends
	 * nor is sent a snapshot, so the link stays byte-identical to today. */
	REMAPPR_NODE_CAP_INPUT_REFRESH = 1u << 7,
	/* §N4c mode-A position forwarding: the node speaks physical-position
	 * semantics — a follower forwards raw matrix positions upstream and a
	 * coordinator resolves them through a cluster keymap (TBL_CLUSTER, config-blob
	 * table id 21), rather than exchanging pre-resolved HID usages (mode B). A
	 * mode-A node advertises the bit; each hop negotiates position semantics from
	 * its peer's caps, so a peer without the bit keeps mode B and the link stays
	 * byte-identical. Selected at runtime by the config-blob personality fwd_mode
	 * byte (REMAPPR_FWD_MODE_PHYSICAL); a build without
	 * CONFIG_REMAPPR_NODE_BUS_POSITION_FWD never sets it. */
	REMAPPR_NODE_CAP_POSITION = 1u << 8,
	/* §6 (N5b) election/roster authentication: the node MACs its ELECTION_OFFER
	 * / ROLE_ANNOUNCE / MAIN_HANDOVER / ROSTER_SYNC with the cluster PSK
	 * (HMAC-SHA256, REMAPPR_ELECT_MAC_LEN-byte tail). The bit advertises the
	 * capability; enforcement keys off whether THIS node holds a PSK, so an
	 * un-MAC'd or keyless peer is a default election loser yet still a working
	 * follower. A cluster with no PSK provisioned never sets it — wire unchanged. */
	REMAPPR_NODE_CAP_ELECT_MAC = 1u << 9,
	/* §8 (N6) runtime node-bus baud switch: the node can renegotiate its USART
	 * baud on a live link via BAUD_SWITCH_REQ/ACK (e.g. a gaming link profile
	 * raising it to 2 Mbaud). The bit advertises the capability; a peer without
	 * it never receives a REQ and the link stays at the devicetree baud. Set
	 * only when CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH is enabled. */
	REMAPPR_NODE_CAP_BAUD_SWITCH = 1u << 10,
	/* §N4c self-describing join: the node appends its own input geometry
	 * (rows, cols, encoder count, pointer count) to its HELLO, after the UID.
	 * A coordinator that sees the bit can PLACE the node in the cluster address
	 * space itself — sizing a position range from the advertised rows*cols —
	 * instead of requiring a static per-follower TBL_CLUSTER entry keyed by UID.
	 * The bit gates the tail parse (a peer without it sends the bare UID body and
	 * the wire stays byte-identical), so geometry is append-only and mixed-version
	 * safe: an old coordinator ignores the tail and falls back to the static map. */
	REMAPPR_NODE_CAP_GEOMETRY = 1u << 11,
	/* Slider cluster proposal A2: the node appends a u8 slider count to its
	 * HELLO (REMAPPR_HELLO_SLIDER_WIRE, after the geometry tail when that is
	 * there), so a coordinator places its sliders in the cluster slider space
	 * and resolves its SLIDER input events. Gated by the bit; a coordinator
	 * without it ignores the byte and the follower's slider moves. */
	REMAPPR_NODE_CAP_SLIDERS = 1u << 12,
	/* Any-device clusters (docs/plans/universal-device-model.md §9.3, D5): the node
	 * sends and accepts MOTION and SCROLL input events. A member sends them
	 * only to a parent that advertises the bit. */
	REMAPPR_NODE_CAP_MOTION = 1u << 13,
	/* As MOTION, for AXIS input events. */
	REMAPPR_NODE_CAP_AXES = 1u << 14,
	/* §5.1 cluster identity: HELLO carries the cluster tail
	 * (REMAPPR_HELLO_CLUSTER_WIRE) and ROSTER_SYNC the coordinator's cluster id
	 * (REMAPPR_ROSTER_FLAG_CLUSTER). Set only by an image with
	 * CONFIG_REMAPPR_CLUSTER; a peer without it keeps today's bytes. */
	REMAPPR_NODE_CAP_CLUSTER_ID = 1u << 15,
	/* §5.2 side: HELLO carries the side tail (REMAPPR_HELLO_SIDE_WIRE). */
	REMAPPR_NODE_CAP_SIDE = 1u << 16,
	/* §7.3: the node serves RUCP frames relayed to it (REMAPPR_PKT_RUCP_RELAY)
	 * and relays CLUSTER.RELAY requests to its cluster. */
	REMAPPR_NODE_CAP_RUCP_RELAY = 1u << 17,
	/* Bit 18 (EVENT_STAMP) is reserved for capture stamps (§5.10). */
	/* §5.8 cluster power: the HEARTBEAT carries a power byte after the status
	 * tail (REMAPPR_NODE_HB_POWER_*). Set only by an image with
	 * CONFIG_REMAPPR_CLUSTER_POWER; a peer without it keeps today's bytes. */
	REMAPPR_NODE_CAP_POWER_LEVEL = 1u << 19,
	/* §5.2 side resolution: the HEARTBEAT carries a side tail after the power
	 * byte, or after the status tail without one (REMAPPR_NODE_HB_SIDE_LEN). Set
	 * only by an image with CONFIG_REMAPPR_CLUSTER. */
	REMAPPR_NODE_CAP_SIDE_STATUS = 1u << 20,
	/* §9.2 function reports (REMAPPR_PKT_FN_REPORT). To a child: the reports
	 * reach a coordinator that takes them (a relay repeats its own parent's
	 * answer). To a parent: this node may send them, its own or a relayed one. */
	REMAPPR_NODE_CAP_FN_REPORT = 1u << 21,
};

/*
 * §9.2 function report payload (CONTROL type REMAPPR_PKT_FN_REPORT):
 *
 *   u8 fn        which function: the number of its REMAPPR_FN_* bit
 *   u8 instance  which of the member's functions of that kind (only 0 so far)
 *   u8 seq       counts the reports the member sent; for diagnosis
 *   report       the function's whole state, of a fixed length per fn
 *
 * GAMEPAD: the 17-byte HID report (lib/joystick): u32 buttons, u8 hat (8 =
 * centred), six i16 axes.
 */
#define REMAPPR_FN_REPORT_HDR_LEN     3U
#define REMAPPR_FN_REPORT_GAMEPAD     4U
#define REMAPPR_FN_REPORT_GAMEPAD_LEN 17U
/** Bytes of a gamepad report before its axes: the buttons and the hat. */
#define REMAPPR_FN_REPORT_GAMEPAD_KEYS_LEN 5U
/** Largest report of any function, and its payload. */
#define REMAPPR_FN_REPORT_LEN_MAX  REMAPPR_FN_REPORT_GAMEPAD_LEN
#define REMAPPR_FN_REPORT_WIRE_MAX (REMAPPR_FN_REPORT_HDR_LEN + REMAPPR_FN_REPORT_LEN_MAX)

/** A function report; @c data points into the decoded buffer. */
struct remappr_fn_report {
	uint8_t        fn;       /**< REMAPPR_FN_REPORT_* */
	uint8_t        instance;
	uint8_t        seq;
	uint8_t        len;      /**< must be the length @c fn has */
	const uint8_t *data;
};

/** Serialize @p r into @p out. @return the payload length or negative err. */
int remappr_fn_report_encode(const struct remappr_fn_report *r, uint8_t *out, size_t out_cap);

/** Deserialize a function report (@p in, @p len) into @p r. An unknown function
 *  or instance, or a length the function does not have, is REMAPPR_NP_EINVAL. */
int remappr_fn_report_decode(const uint8_t *in, size_t len, struct remappr_fn_report *r);

/** Whether a gamepad report says nothing is held: no button, hat and axes centred. */
bool remappr_fn_report_gamepad_at_rest(const uint8_t data[REMAPPR_FN_REPORT_GAMEPAD_LEN]);

/*
 * §7.3 RUCP relay payload (CONTROL type REMAPPR_PKT_RUCP_RELAY), little-endian:
 *
 *   u16 target   cluster short-id of the node meant to take it
 *   u16 origin   cluster short-id of the node that sent it
 *   u8  kind     REMAPPR_RUCP_RELAY_REQ (to a member) or _REPLY (back)
 *   frame        the 0xE2 frame verbatim, 1..REMAPPR_RUCP_RELAY_FRAME_MAX
 *
 * The frame is opaque to every hop: a sealed frame stays sealed end to end.
 */
#define REMAPPR_RUCP_RELAY_HDR_LEN   5U
#define REMAPPR_RUCP_RELAY_FRAME_MAX 64U
#define REMAPPR_RUCP_RELAY_REQ       0U
#define REMAPPR_RUCP_RELAY_REPLY     1U

/** A decoded RUCP relay payload; @c frame points into the decoded buffer. */
struct remappr_rucp_relay {
	uint16_t       target;
	uint16_t       origin;
	uint8_t        kind;
	const uint8_t *frame;
	uint8_t        frame_len;
};

/** Serialize @p r into @p out. @return the payload length or negative err. */
int remappr_rucp_relay_encode(const struct remappr_rucp_relay *r, uint8_t *out,
			      size_t out_cap);

/** Deserialize a relay payload (@p in, @p len) into @p r. */
int remappr_rucp_relay_decode(const uint8_t *in, size_t len, struct remappr_rucp_relay *r);

/* §6 (N5b): the election/roster MAC is HMAC-SHA256 truncated to this many bytes,
 * appended after the FSM payload of an authenticated control message. Decoders
 * read a fixed/counted body and ignore trailing bytes, so the tag is append-only
 * and backward-compatible (old firmware just skips it). */
#define REMAPPR_ELECT_MAC_LEN 8U

/*
 * §N4b-2 HEARTBEAT status tail — appended after the config-ident base (the
 * config-sync version+crc32, or the bare config hash) when the sender advertises
 * REMAPPR_NODE_CAP_ROLE_STATUS. Little-endian, append-only:
 *
 *   u8  role    1 = coordinator (input-merging main), 0 = follower
 *   u16 term    election term (0 when the election FSM is not compiled in)
 *   u8  flags   REMAPPR_NODE_HB_FLAG_*
 *
 * Old firmware ignores the trailing bytes; the base parse is unchanged.
 */
#define REMAPPR_NODE_HB_STATUS_TAIL_LEN 4U
#define REMAPPR_NODE_HB_FLAG_BUSY       (1u << 0) /* sender is in a degrade hold-off */
/* Child to parent (§9.2): the answer the child holds from the parent's last HELLO,
 * cap FN_REPORT and the gamepad function bit. A parent whose answer is another one
 * greets again, so a lost HELLO heals. */
#define REMAPPR_NODE_HB_FLAG_FN_REPORT  (1u << 1)
#define REMAPPR_NODE_HB_FLAG_FN_GAMEPAD (1u << 2)

/*
 * §5.8 HEARTBEAT power byte, after the status tail when the sender advertises
 * REMAPPR_NODE_CAP_POWER_LEVEL: the sender's applied power level (enum
 * remappr_power_level) and whether an input is held on it or below it. A parent
 * reads HELD (one hold per child), a child reads the level (it may follow it).
 */
#define REMAPPR_NODE_HB_POWER_LEN        1U
#define REMAPPR_NODE_HB_POWER_LEVEL_MASK 0x03U
#define REMAPPR_NODE_HB_POWER_HELD       (1u << 2)

/*
 * §5.2 HEARTBEAT side tail, last, when the sender advertises
 * REMAPPR_NODE_CAP_SIDE_STATUS: u8 side, u8 side_source (the claimed ones, not
 * the effective side), u8 flags (REMAPPR_SIDE_FLAG_*, cluster_id.h).
 */
#define REMAPPR_NODE_HB_SIDE_LEN 3U

/** Decoded HELLO payload (host representation — not the wire layout). Carried
 *  as the payload of a CONTROL frame of type REMAPPR_PKT_HELLO. */
struct remappr_hello {
	uint16_t proto_min;   /**< lowest wire version the node accepts */
	uint16_t proto_max;   /**< highest wire version the node accepts */
	uint32_t caps;        /**< OR of enum remappr_node_cap */
	uint8_t  port_count;  /**< number of node-bus ports on this node */
	uint32_t max_baud;    /**< highest UART baud the node supports (bps) */
	uint8_t  uid_len;     /**< UID length, <= REMAPPR_HELLO_UID_MAX */
	uint8_t  uid[REMAPPR_HELLO_UID_MAX]; /**< hardware unique id */
	/* §N4c self-describing join — geometry tail, present iff the sender set
	 * REMAPPR_NODE_CAP_GEOMETRY. The encoder writes the tail when @ref
	 * has_geometry is set (the caller owns setting the cap bit alongside it);
	 * the decoder sets @ref has_geometry only when the bit AND the bytes are
	 * both there, so a truncated tail reads as "no geometry", never as zeros. */
	bool     has_geometry;   /**< geometry fields below are meaningful */
	uint8_t  rows;           /**< matrix rows this node scans */
	uint8_t  cols;           /**< matrix columns this node scans */
	uint16_t encoder_count;  /**< encoders this node reports */
	uint16_t pointer_count;  /**< pointing devices this node reports */
	/* Slider tail, present iff REMAPPR_NODE_CAP_SLIDERS: as for geometry, the
	 * encoder writes it when @ref has_sliders is set (the caller sets the
	 * bit), the decoder only when the bit AND the byte are there. */
	bool     has_sliders;    /**< slider_count below is meaningful */
	uint8_t  slider_count;   /**< sliders this node reports */
	/* Cluster tail, present iff REMAPPR_NODE_CAP_CLUSTER_ID: same rule as the
	 * tails above (the caller sets the bit with @ref has_cluster). */
	bool     has_cluster;    /**< the cluster fields below are meaningful */
	uint64_t cluster_id;     /**< 0 = not in a cluster */
	uint8_t  id_source;      /**< enum remappr_cluster_id_source */
	uint32_t function_bits;  /**< REMAPPR_FN_* this node serves */
	uint8_t  fw_major;
	uint8_t  fw_minor;
	uint8_t  fw_patch;
	/* Side tail, present iff REMAPPR_NODE_CAP_SIDE. */
	bool     has_side;       /**< side and side_source are meaningful */
	uint8_t  side;           /**< REMAPPR_SIDE_* (0xFF = unknown) */
	uint8_t  side_source;    /**< enum remappr_side_source */
};

/**
 * Serialize @p hello into a CONTROL payload buffer @p out (suitable to pass to
 * remappr_ctrl_frame with type REMAPPR_PKT_HELLO). @return payload length
 * (REMAPPR_HELLO_WIRE_MIN + uid_len, plus REMAPPR_HELLO_GEOM_WIRE when
 * @c has_geometry) or negative err.
 */
int remappr_hello_encode(const struct remappr_hello *hello,
			 uint8_t *out, size_t out_cap);

/** Deserialize a HELLO payload (@p in, @p len) into @p hello. */
int remappr_hello_decode(const uint8_t *in, size_t len,
			 struct remappr_hello *hello);

/**
 * §12/§N4c NODE_DESCRIPTOR — a relay re-stating a descendant's identity upstream,
 * tagged with the short-id the main granted it. A relayed node's HELLO stops at
 * its parent, so without this the main knows the short-id it minted but not WHOSE
 * it is, and a mode-A event from beyond one hop cannot be mapped to a cluster
 * node. Carried as the payload of a CONTROL frame of type
 * REMAPPR_PKT_NODE_DESCRIPTOR: a u16 short-id followed verbatim by the child's
 * HELLO payload (identity + the §N4c geometry tail, unmodified).
 */
struct remappr_node_desc {
	uint16_t short_id;          /**< the id the main granted this node */
	struct remappr_hello hello; /**< the node's own HELLO, as its parent saw it */
};

/** Smallest NODE_DESCRIPTOR payload: the short-id plus a UID-less HELLO. */
#define REMAPPR_NODE_DESC_WIRE_MIN (2U + REMAPPR_HELLO_WIRE_MIN)

/** Largest NODE_DESCRIPTOR payload: the short-id plus the largest HELLO. */
#define REMAPPR_NODE_DESC_WIRE_MAX (2U + REMAPPR_HELLO_WIRE_MAX)

/** Serialize @p d into @p out. @return payload length or negative err. */
int remappr_node_desc_encode(const struct remappr_node_desc *d, uint8_t *out,
			     size_t out_cap);

/** Deserialize a NODE_DESCRIPTOR payload (@p in, @p len) into @p d. */
int remappr_node_desc_decode(const uint8_t *in, size_t len,
			     struct remappr_node_desc *d);

/**
 * Negotiate the highest wire version common to a local [min,max] and a remote
 * [min,max] (§36). @return the negotiated version (> 0), or REMAPPR_NP_EVERSION
 * if the ranges do not overlap (caller must then go IDLE, never half-work).
 */
int remappr_proto_negotiate(uint16_t local_min, uint16_t local_max,
			    uint16_t remote_min, uint16_t remote_max);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_PROTO_MSG_H_ */
