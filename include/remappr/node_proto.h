/*
 * Remappr node-bus wire codec — framing, CRC and byte-exact (de)serialization
 * for the USART node bus (architecture plan §11/§12). Pure C, no Zephyr
 * dependency, fully bounds-checked, so it is the fuzzable "wire gate" that the
 * node-bus glue (subsys/remappr/node_bus, §11) and the cluster simulator
 * (tools/cluster_sim, §35) both build on.
 *
 * Two packet classes share one framing pipeline:
 *
 *   INPUT_EVENT (fast path, §12): 6-byte record, CRC-8/CCITT, fire-and-forget.
 *   CONTROL     (slow path, §12): 14-byte header + payload (<=128), CRC-16/CCITT,
 *                                 ACKed/retried by the layer above.
 *
 * On the wire every frame is:  record || CRC  -> COBS  -> 0x00 delimiter.
 *
 * Serialization rule (§12): wire formats are byte-layout specs, little-endian,
 * written/read field-by-field. Structs are NEVER cast or memcpy'd to the wire —
 * that is how padding/ABI drift bugs happen. The decoded structs below are host
 * representations only; CI freezes the wire layout with golden fixtures and
 * offset asserts (§35).
 *
 * The CRC algorithms are bit-compatible with Zephyr's crc8_ccitt()/crc16_ccitt()
 * so the on-target bus may use either implementation interchangeably.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_NODE_PROTO_H_
#define REMAPPR_NODE_PROTO_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- frame delimiter + CRC seeds ----------------------------------------- */

/** COBS frame delimiter (§12). A decoded record never contains this byte once
 *  COBS-encoded, so it unambiguously marks frame boundaries on the wire. */
#define REMAPPR_FRAME_DELIMITER 0x00U

/** CRC-8/CCITT seed — matches Zephyr CRC8_CCITT_INITIAL_VALUE. */
#define REMAPPR_CRC8_SEED  0xFFU
/** CRC-16/CCITT (Kermit) seed — matches a Zephyr crc16_ccitt(0, ...) call. */
#define REMAPPR_CRC16_SEED 0x0000U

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
};

/** INPUT_EVENT kind — the 4-bit type field packed into record byte 0. Distinct
 *  from enum remappr_pkt_type (which selects CONTROL frames). */
enum remappr_input_kind {
	REMAPPR_INPUT_KEY     = 0x0,
	REMAPPR_INPUT_ENCODER = 0x1,
	REMAPPR_INPUT_POINTER = 0x2,
	/* 0x3..0xF reserved (slider/touch/joystick, §12). */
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

/* ==========================================================================
 * CRC (bit-compatible with Zephyr), §12
 * ========================================================================== */

uint8_t  remappr_crc8_ccitt(const uint8_t *data, size_t len);
uint16_t remappr_crc16_ccitt(const uint8_t *data, size_t len);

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
};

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
};

/**
 * Serialize @p hello into a CONTROL payload buffer @p out (suitable to pass to
 * remappr_ctrl_frame with type REMAPPR_PKT_HELLO). @return payload length
 * (REMAPPR_HELLO_WIRE_MIN + uid_len) or negative err.
 */
int remappr_hello_encode(const struct remappr_hello *hello,
			 uint8_t *out, size_t out_cap);

/** Deserialize a HELLO payload (@p in, @p len) into @p hello. */
int remappr_hello_decode(const uint8_t *in, size_t len,
			 struct remappr_hello *hello);

/**
 * Negotiate the highest wire version common to a local [min,max] and a remote
 * [min,max] (§36). @return the negotiated version (> 0), or REMAPPR_NP_EVERSION
 * if the ranges do not overlap (caller must then go IDLE, never half-work).
 */
int remappr_proto_negotiate(uint16_t local_min, uint16_t local_max,
			    uint16_t remote_min, uint16_t remote_max);

/* ==========================================================================
 * Join pipeline state machine (§12)
 * ========================================================================== *
 * The main's per-downstream-port view of a joining node. Pure logic: the glue
 * (subsys/remappr/node_bus) injects events and the wall clock (now_ms) and
 * performs the returned actions; the cluster simulator drives the same FSM with
 * virtual time. One bus port owns one struct remappr_join.
 *
 *   IDLE --detect--> DEBOUNCE --(timeout)--> HELLO_WAIT --hello-->
 *   TIME_SYNC --time_synced--> CONFIG_CHECK --hash--> READY | CONFIG_SYNC->READY
 *
 * DETECT deassert from any state returns to IDLE; from READY it also emits
 * SYNTHESIZE_RELEASES so the departed subtree leaves no stuck keys (rule 21).
 * A HELLO whose version range does not overlap drives GO_INCOMPATIBLE / the
 * INCOMPATIBLE state — the node never half-joins (§36).
 */

enum remappr_join_state {
	REMAPPR_JOIN_IDLE = 0,
	REMAPPR_JOIN_DEBOUNCE,   /**< DETECT asserted, waiting out the bounce window */
	REMAPPR_JOIN_HELLO_WAIT, /**< port open, our HELLO sent, awaiting theirs */
	REMAPPR_JOIN_TIME_SYNC,  /**< short-ID assigned, time-sync in progress */
	REMAPPR_JOIN_CONFIG_CHECK, /**< time synced, awaiting the config hash */
	REMAPPR_JOIN_CONFIG_SYNC,  /**< config mismatch, pulling the blob */
	REMAPPR_JOIN_READY,        /**< operational — input events accepted */
	REMAPPR_JOIN_INCOMPATIBLE, /**< no common version; IDLE until unplug (§36) */
};

/** Actions the FSM asks the glue to perform — a bitmask, since one event can
 *  trigger several (e.g. a good HELLO assigns the short-ID and starts time-sync).
 *  The glue should perform them in ascending bit order. */
enum remappr_join_action {
	REMAPPR_JOIN_ACT_NONE              = 0,
	REMAPPR_JOIN_ACT_OPEN_AND_HELLO    = 1u << 0, /**< open port @ control baud, send HELLO */
	REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID   = 1u << 1, /**< send the assigned short-ID */
	REMAPPR_JOIN_ACT_START_TIME_SYNC   = 1u << 2,
	REMAPPR_JOIN_ACT_REQUEST_CONFIG_SYNC = 1u << 3,
	REMAPPR_JOIN_ACT_MARK_READY        = 1u << 4, /**< port is READY (expect STATE_SNAPSHOT) */
	REMAPPR_JOIN_ACT_SYNTHESIZE_RELEASES = 1u << 5, /**< release the departed subtree's keys */
	REMAPPR_JOIN_ACT_SWAP_AND_RETRY    = 1u << 6, /**< auto-crossover: swap TX/RX, resend HELLO */
	REMAPPR_JOIN_ACT_GO_INCOMPATIBLE   = 1u << 7, /**< report + idle, version mismatch */
};

/** Per-port join parameters (injected, const for the port's lifetime). */
struct remappr_join_config {
	uint32_t debounce_ms;      /**< DETECT debounce window (20–50 ms, §11) */
	uint32_t hello_timeout_ms; /**< HELLO reply wait before crossover retry */
	uint16_t local_proto_min;  /**< our advertised version range (§36) */
	uint16_t local_proto_max;
	uint16_t assign_short_id;  /**< short-ID the main assigns this node */
	uint32_t local_config_hash; /**< current cluster config hash (§19) */
};

struct remappr_join {
	const struct remappr_join_config *cfg;
	enum remappr_join_state state;
	uint32_t deadline_ms;     /**< debounce / HELLO-timeout expiry */
	uint16_t negotiated_ver;  /**< valid once past HELLO_WAIT */
	uint16_t short_id;        /**< assigned short-ID (== cfg->assign_short_id) */
	bool     crossover_tried; /**< auto-crossover probe already attempted */
};

/** Initialize a port's join FSM to IDLE with the given config. */
void remappr_join_init(struct remappr_join *j,
		       const struct remappr_join_config *cfg);

/** DETECT line change (true = node present). @return action bitmask. */
uint32_t remappr_join_detect(struct remappr_join *j, bool asserted,
			     uint32_t now_ms);

/** A HELLO arrived from the peer. @return action bitmask. */
uint32_t remappr_join_hello(struct remappr_join *j,
			    const struct remappr_hello *remote, uint32_t now_ms);

/** Time-sync completed (§23). @return action bitmask. */
uint32_t remappr_join_time_synced(struct remappr_join *j, uint32_t now_ms);

/** The peer's config hash (from a heartbeat). @return action bitmask. */
uint32_t remappr_join_config_hash(struct remappr_join *j, uint32_t remote_hash,
				  uint32_t now_ms);

/** CONFIG_SYNC pull finished (§19). @return action bitmask. */
uint32_t remappr_join_config_synced(struct remappr_join *j, uint32_t now_ms);

/** Advance time — fires debounce expiry and HELLO timeouts. @return action bitmask. */
uint32_t remappr_join_tick(struct remappr_join *j, uint32_t now_ms);

/** True once the port has reached READY. */
bool remappr_join_is_ready(const struct remappr_join *j);

/* ==========================================================================
 * Packet forwarding decision (§11)
 * ========================================================================== *
 * Intermediate nodes forward packets, they do not run behavior on them. These
 * helpers decide the disposition of a deframed packet; the glue maps the verdict
 * to physical ports using its topology (parent port for upstream, all-but-ingress
 * for a flood). No routing table is needed at this layer.
 */
enum remappr_fwd {
	REMAPPR_FWD_DROP    = 0, /**< discard (TTL expired, not for us) */
	REMAPPR_FWD_CONSUME,     /**< deliver locally, do not forward */
	REMAPPR_FWD_FORWARD,     /**< forward onward, do not deliver locally */
	REMAPPR_FWD_FLOOD,       /**< deliver locally AND forward (broadcast) */
};

/**
 * Disposition of an INPUT_EVENT (§11): input flows child -> main, so the main
 * consumes it and every other node forwards it upstream.
 */
enum remappr_fwd remappr_forward_input(bool is_main);

/**
 * Disposition of a CONTROL frame for the node @p my_node_id. Unicast to us is
 * CONSUMEd; broadcast is FLOODed (and also consumed); anything else is FORWARDed
 * toward its destination. Forwarding/flooding decrements @p h->hop_limit; a frame
 * that would forward with hop_limit already 0 is DROPped (loop/TTL guard).
 * @p h->hop_limit is mutated in place when the verdict forwards.
 */
enum remappr_fwd remappr_forward_control(struct remappr_ctrl_header *h,
					 uint16_t my_node_id);

/* ==========================================================================
 * Per-link TX queue (§11)
 * ========================================================================== *
 * Bounded, caller-provided storage (no allocation). Two traffic classes with
 * distinct overflow policy: INPUT is lossy (drop the OLDEST queued input and
 * bump a sticky counter — newer key state supersedes older), CONTROL is lossless
 * (a full queue back-pressures the caller, REMAPPR_NP_EFULL, and is never
 * dropped). Pushing never blocks the scan/engine thread.
 */

/** Each slot holds one fully-framed packet (largest is a CONTROL frame). */
#define REMAPPR_TX_SLOT_SIZE REMAPPR_CTRL_FRAME_MAX

enum remappr_tx_class {
	REMAPPR_TX_INPUT   = 0,
	REMAPPR_TX_CONTROL = 1,
};

struct remappr_tx_slot {
	uint8_t  cls;  /**< enum remappr_tx_class */
	uint16_t len;
	uint8_t  data[REMAPPR_TX_SLOT_SIZE];
};

struct remappr_tx_queue {
	struct remappr_tx_slot *slots; /**< caller-owned array of @p cap slots */
	uint16_t cap;
	uint16_t count;
	uint16_t head;          /**< index of the oldest queued slot */
	uint32_t input_drops;   /**< sticky count of dropped input events */
};

/** Initialize a queue over caller-provided @p slots (@p cap entries). */
void remappr_tx_queue_init(struct remappr_tx_queue *q,
			   struct remappr_tx_slot *slots, uint16_t cap);

/**
 * Enqueue a framed packet. INPUT never fails: on overflow it drops the oldest
 * queued input (or itself if only CONTROL is queued) and bumps input_drops.
 * CONTROL returns REMAPPR_NP_EFULL when the queue is full (back-pressure).
 * @return REMAPPR_NP_OK, REMAPPR_NP_EFULL, or REMAPPR_NP_E* on a bad argument.
 */
int remappr_tx_queue_push(struct remappr_tx_queue *q, const uint8_t *frame,
			  uint16_t len, enum remappr_tx_class cls);

/**
 * Dequeue the oldest packet into @p out. @return its length (>0), or
 * REMAPPR_NP_EEMPTY if the queue is empty / REMAPPR_NP_ENOSPC if @p out is small.
 * @p out_cls (optional) receives the traffic class.
 */
int remappr_tx_queue_pop(struct remappr_tx_queue *q, uint8_t *out,
			 uint16_t out_cap, enum remappr_tx_class *out_cls);

/** Number of queued packets. */
uint16_t remappr_tx_queue_count(const struct remappr_tx_queue *q);

/** Sticky count of input events dropped to overflow since init. */
uint32_t remappr_tx_queue_input_drops(const struct remappr_tx_queue *q);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_PROTO_H_ */
