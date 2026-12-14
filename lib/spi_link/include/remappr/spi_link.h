/*
 * Remappr SPI link protocol v2 codec (architecture plan §14): the framed
 * transport between the system's main MCU and the radio coprocessor on the
 * split hardware tier (e.g. STM32U5A5 + nRF54L15). Pure C, no Zephyr
 * dependency, fully bounds-checked — the native_sim-tested core under the
 * main-side SPI radio backend (M7.5b) and the coprocessor's SPI link service
 * (M7.5c).
 *
 * What lives here (and what does not):
 *
 *   - frame codec        {len|type|seq|flags|payload|CRC-16} encode/decode
 *   - opcode space       the §14 command set, direction-namespaced
 *   - version handshake   min/max + capability negotiation (§14, §36)
 *   - credit accounting   per-class RX-credit flow control (§14)
 *
 * This protocol carries ONLY 2.4 GHz link traffic and link control. BLE goes
 * over standard HCI-over-SPI (`zephyr,bt-hci-spi`), never through here (§13).
 * Unlike v1 there is no raw ESB passthrough: the coprocessor owns the whole
 * radio_link core (beacon tracking, pairing, session FSM, bonds), so the main
 * MCU speaks high-level verbs — send-input, pair-start, session-resume — and
 * the coprocessor recovers its own session from the stored LTK across resets
 * (§14 RESET_NOTIFY). The framing here moves those verbs, nothing lower.
 *
 * Serialization rule (§12 applies bus-wide): wire formats are byte-layout
 * specs, little-endian, written/read field-by-field. Structs are NEVER cast or
 * memcpy'd to the wire. Decoded views point back into the caller's buffer.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SPI_LINK_H_
#define REMAPPR_SPI_LINK_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- protocol version (negotiated after every radio-MCU reset, §14) ------- */

/** SPI link wire-protocol version this build speaks. v1 had no framing, flow
 *  control, recovery or versioning; v2 specifies all of it (§14). Bump on any
 *  wire change — the post-reset handshake advertises [min, max] + caps and
 *  negotiates; a mismatch holds the link down (no silent misbehavior, §36). */
#define REMAPPR_SPI_LINK_PROTO_VERSION 3U

/** Oldest/newest wire version this build can interoperate with. v3 adds the
 *  read-back verbs (GET_SHORT_ID / GET_ERR_COUNTERS) gated on a caps bit, so a
 *  v3 build still interoperates with a v2 peer: MIN stays 2, the handshake
 *  negotiates down to 2, and the caps AND leaves read-back unsupported (the main
 *  keeps its graceful stubs). Mixed flash is routine — the main and coproc are
 *  flashed separately, so skew is expected (§14, §36). */
#define REMAPPR_SPI_LINK_VERSION_MIN 2U
#define REMAPPR_SPI_LINK_VERSION_MAX 3U

/* ---- version capability bits (VERSION.caps, ANDed during negotiation) ----- */

/** The peer answers the v3 read-back verbs (GET_SHORT_ID, GET_ERR_COUNTERS). A
 *  v2 build never sets it (caps was always 0), so negotiation's AND leaves it
 *  clear and the main keeps returning the graceful stubs — no version sniffing
 *  on the read-back path, just the bit. */
#define REMAPPR_SPI_LINK_CAP_READBACK (1U << 0)

/** The peer takes SET_RADIO_CONFIG (device-config plan, step 2): the radio
 *  settings the main MCU's config carries. The main sends them only when the
 *  negotiated caps hold this bit, so an older coprocessor never sees the verb
 *  and simply keeps its build defaults. */
#define REMAPPR_SPI_LINK_CAP_RADIO_CONFIG (1U << 1)

/** The peer takes a 1 + 22-byte KBD_STATE input frame: the whole NKRO report
 *  (usages 0x00..0xA7), which it splits into the radio's KBD_STATE and KBD_EXT
 *  reports. Without it the main sends the old 1 + 16-byte frame, which an
 *  older coprocessor requires (it drops any other length). */
#define REMAPPR_SPI_LINK_CAP_KBD_EXT (1U << 2)

/** The peer's SPI peripheral is re-armed within microseconds of each
 *  transaction (the coprocessor's always-armed backend), not after a thread
 *  wakes. The main may then shorten the gap it leaves before each write
 *  (CONFIG_REMAPPR_RADIO_SPI_ARMED_GAP_US instead of _SEND_GAP_US). Without it
 *  the main keeps the long gap a one-transfer-per-wakeup peripheral needs. */
#define REMAPPR_SPI_LINK_CAP_ARMED_RX (1U << 3)

/** The peer answers GET_FW_VERSION with its firmware version (firmware update
 *  plan, phase 1a), which the main reports in FW_GET_INFO. A peer without it
 *  never sees the verb, and FW_GET_INFO lists no coprocessor version. */
#define REMAPPR_SPI_LINK_CAP_FW_VERSION (1U << 4)

/* ---- frame geometry ------------------------------------------------------- */

/*
 * On-wire frame:
 *
 *   off  size  field
 *   0    2     len     u16 LE — payload byte count (0..MAX_PAYLOAD)
 *   2    1     type    opcode (see enum remappr_spi_link_type)
 *   3    1     seq     per-direction sequence counter (wraps at 256)
 *   4    1     flags   REMAPPR_SPI_LINK_FLAG_*
 *   5    len   payload
 *   5+len 2    crc16   u16 LE — CRC-16/CCITT(Kermit) over bytes [0 .. 4+len]
 *                       (the header AND payload, i.e. everything but the CRC)
 */
#define REMAPPR_SPI_LINK_HDR_LEN  5U
#define REMAPPR_SPI_LINK_CRC_LEN  2U
#define REMAPPR_SPI_LINK_OVERHEAD (REMAPPR_SPI_LINK_HDR_LEN + REMAPPR_SPI_LINK_CRC_LEN)

/** Largest payload a single frame carries. Sized to hold a full on-air RX
 *  frame (REMAPPR_RADIO_PKT_MAX = 82) plus its SPI-side metadata (channel,
 *  pipe, RSSI), or a firmware-update chunk, with headroom. */
#define REMAPPR_SPI_LINK_MAX_PAYLOAD 128U

/** Largest complete frame on the wire. */
#define REMAPPR_SPI_LINK_FRAME_MAX \
	(REMAPPR_SPI_LINK_HDR_LEN + REMAPPR_SPI_LINK_MAX_PAYLOAD + REMAPPR_SPI_LINK_CRC_LEN)

/** Encoded length of a frame carrying @p plen payload bytes. */
#define REMAPPR_SPI_LINK_FRAME_LEN(plen) (REMAPPR_SPI_LINK_OVERHEAD + (size_t)(plen))

/** CRC-16/CCITT (Kermit) seed — bit-compatible with Zephyr crc16_ccitt(0,…)
 *  and the node-bus codec, so a frame CRC'd on either MCU matches on the wire. */
#define REMAPPR_SPI_LINK_CRC_SEED 0x0000U

/* ---- flags ---------------------------------------------------------------- */

/*
 * RESERVED — defined by §14 but implemented by neither end today: every
 * production frame is sent with flags 0 and no receiver checks them. Control
 * reliability currently rests on CTRL credits + inter-frame pacing (main side)
 * and the host's relay retry, not on per-frame ACKs. Keep the bit values
 * frozen so a future ACK'd SEND_CTRL can claim them without a wire break.
 */
/** Sender wants this frame acknowledged (control class reliability, §14). */
#define REMAPPR_SPI_LINK_FLAG_ACK_REQ (1U << 0)
/** This frame IS an acknowledgement; payload[0] echoes the acked seq. */
#define REMAPPR_SPI_LINK_FLAG_ACK     (1U << 1)

/* ---- opcodes (§14 command set, direction-namespaced) ---------------------- */

/*
 * One u8 type space, partitioned by direction so a stray frame on the wrong
 * link half is always rejectable:
 *   0x00        reserved NOP / idle
 *   0x01..0x0F  shared (either direction) — handshake
 *   0x10..0x7F  main MCU -> radio MCU
 *   0x80..0xFF  radio MCU -> main MCU
 */
enum remappr_spi_link_type {
	REMAPPR_SPI_LINK_NOP             = 0x00,

	/* shared handshake */
	REMAPPR_SPI_LINK_VERSION         = 0x01, /* payload: min u8, max u8, caps u16 LE */

	/* main -> radio */
	REMAPPR_SPI_LINK_SET_MODE        = 0x10, /* payload: mode u8 (see _MODE_*) */
	REMAPPR_SPI_LINK_SEND_INPUT      = 0x11, /* payload: on-air input frame (fire-and-forget) */
	REMAPPR_SPI_LINK_SEND_CTRL       = 0x12, /* payload: control frame (acked) */
	REMAPPR_SPI_LINK_PAIR_START      = 0x13,
	REMAPPR_SPI_LINK_PAIR_STOP       = 0x14,
	REMAPPR_SPI_LINK_SESSION_RESUME  = 0x15,
	REMAPPR_SPI_LINK_SLEEP           = 0x16,
	REMAPPR_SPI_LINK_WAKE            = 0x17,
	REMAPPR_SPI_LINK_GET_STATUS      = 0x18,
	REMAPPR_SPI_LINK_UNPAIR          = 0x19, /* forget bond, re-arm pair (P1) */
	REMAPPR_SPI_LINK_SET_ROLE        = 0x1A, /* payload: §5 election-role u8 */
	REMAPPR_SPI_LINK_GET_SHORT_ID    = 0x1B, /* v3: read self short-id (reply SHORT_ID) */
	REMAPPR_SPI_LINK_GET_ERR_COUNTERS = 0x1C, /* v3: read error counters (reply ERR_COUNTERS) */
	/* 0x1D reserved: GET_LINK_STATS — deferred (§4.3; no node-side data source yet) */
	REMAPPR_SPI_LINK_SET_RADIO_CONFIG = 0x1E, /* CAP_RADIO_CONFIG: payload = 8-byte
						   * radio settings (radio_settings.h) */
	REMAPPR_SPI_LINK_GET_FW_VERSION  = 0x1F, /* CAP_FW_VERSION: reply FW_VERSION */
	REMAPPR_SPI_LINK_FW_BEGIN        = 0x20, /* radio-MCU image bridging, §22 */
	REMAPPR_SPI_LINK_FW_CHUNK        = 0x21,
	REMAPPR_SPI_LINK_FW_GET_OFFSET   = 0x22,
	REMAPPR_SPI_LINK_FW_VERIFY       = 0x23,
	REMAPPR_SPI_LINK_FW_ABORT        = 0x24,

	/* radio -> main */
	REMAPPR_SPI_LINK_LINK_CONNECTED  = 0x80,
	REMAPPR_SPI_LINK_LINK_LOST       = 0x81,
	REMAPPR_SPI_LINK_DONGLE_CONN     = 0x82,
	REMAPPR_SPI_LINK_RX_FRAME        = 0x83, /* payload: received 2.4 GHz frame + meta */
	REMAPPR_SPI_LINK_RSSI_UPDATE     = 0x84, /* RF coexistence feed, §16 */
	REMAPPR_SPI_LINK_CHANNEL_STATS   = 0x85,
	REMAPPR_SPI_LINK_PAIRING_DONE    = 0x86,
	REMAPPR_SPI_LINK_RESET_NOTIFY    = 0x87, /* radio rebooted; main must SESSION_RESUME */
	REMAPPR_SPI_LINK_ERROR           = 0x88, /* payload: err u8 (see _ERR_*) */
	REMAPPR_SPI_LINK_FW_STATUS       = 0x89,
	REMAPPR_SPI_LINK_CREDITS         = 0x8A, /* advertise RX credits: input u16, ctrl u16 LE */
	REMAPPR_SPI_LINK_SHORT_ID        = 0x8B, /* v3 reply to GET_SHORT_ID: short_id u16 LE */
	REMAPPR_SPI_LINK_ERR_COUNTERS    = 0x8C, /* v3 reply to GET_ERR_COUNTERS: see struct */
	/* 0x8D reserved: LINK_STATS reply — deferred (§4.3) */
	REMAPPR_SPI_LINK_FW_VERSION      = 0x8E, /* reply to GET_FW_VERSION: major, minor,
						  * patch u8 (longer = later fields) */
};

/** True if @p type is a main->radio opcode. */
static inline bool remappr_spi_link_is_m2r(uint8_t type)
{
	return type >= 0x10U && type <= 0x7FU;
}

/** True if @p type is a radio->main opcode. */
static inline bool remappr_spi_link_is_r2m(uint8_t type)
{
	return type >= 0x80U;
}

/* ---- payload enums -------------------------------------------------------- */

/** SET_MODE personality — never both at once (no BLE/ESB timeslotting, §13). */
enum remappr_spi_link_mode {
	REMAPPR_SPI_LINK_MODE_2G4 = 1, /* ESB link + this SPI link service */
	REMAPPR_SPI_LINK_MODE_HCI = 2, /* stock zephyr,bt-hci-spi controller */
};

/** Flow-control traffic classes (§14). */
enum remappr_spi_link_class {
	REMAPPR_SPI_LINK_CLASS_INPUT = 0, /* superseded by newer state: drop-oldest */
	REMAPPR_SPI_LINK_CLASS_CTRL  = 1, /* never dropped: sender waits for credit */
	REMAPPR_SPI_LINK_CLASS_COUNT = 2,
};

/** ERROR payload codes. */
enum remappr_spi_link_err {
	REMAPPR_SPI_LINK_ERR_NONE        = 0,
	REMAPPR_SPI_LINK_ERR_BAD_VERSION = 1, /* handshake mismatch — link held down */
	REMAPPR_SPI_LINK_ERR_BAD_MODE    = 2,
	REMAPPR_SPI_LINK_ERR_NO_SESSION  = 3, /* verb needs a resumed session */
	REMAPPR_SPI_LINK_ERR_OVERFLOW    = 4, /* payload too large for the peer */
};

/* ---- decode result codes -------------------------------------------------- */

enum {
	REMAPPR_SPI_LINK_OK        = 0,
	REMAPPR_SPI_LINK_E_SHORT   = -1, /* buffer holds less than a full frame */
	REMAPPR_SPI_LINK_E_LEN     = -2, /* len field exceeds MAX_PAYLOAD */
	REMAPPR_SPI_LINK_E_CRC     = -3, /* CRC mismatch */
	REMAPPR_SPI_LINK_E_ARG     = -4, /* NULL arg / output buffer too small */
};

/* ---- decoded frame view (payload aliases the caller's buffer) ------------- */

struct remappr_spi_link_frame {
	uint8_t        type;
	uint8_t        seq;
	uint8_t        flags;
	uint16_t       len;
	const uint8_t *payload; /* into the decode() input buffer; valid while it is */
};

/** Negotiated protocol-version advertisement (§14 handshake). */
struct remappr_spi_link_version {
	uint8_t  min;
	uint8_t  max;
	uint16_t caps; /* capability bitmap, build-defined */
};

/** Per-class RX-credit window the receiver advertises and the sender spends. */
struct remappr_spi_link_credits {
	uint16_t avail[REMAPPR_SPI_LINK_CLASS_COUNT];
};

/** Radio-link error counters (§20 observability), read back over the v3 link.
 *  Field-for-field the coproc's live counters; the main maps this onto the
 *  host-facing control reply. */
struct remappr_spi_link_err_counters {
	uint32_t mic_fail;     /* AEAD authentication failures */
	uint16_t tx_chan_fail; /* TX channel-busy drops */
	uint16_t link_resync;  /* session resyncs */
};

/* ---- codec ---------------------------------------------------------------- */

/** CRC-16/CCITT (Kermit) over @p len bytes — exposed for tests / the peer. */
uint16_t remappr_spi_link_crc16(const uint8_t *data, size_t len);

/**
 * Encode one frame into @p out (which must hold REMAPPR_SPI_LINK_FRAME_LEN(len)
 * bytes). @p payload may be NULL iff @p len == 0. Returns the encoded byte
 * count, or a negative REMAPPR_SPI_LINK_E_* code.
 */
int remappr_spi_link_encode(uint8_t *out, size_t out_cap, uint8_t type,
			    uint8_t seq, uint8_t flags, const uint8_t *payload,
			    size_t len);

/**
 * Decode the frame at the front of @p buf (@p buf_len bytes available). On
 * success fills @p f (payload aliases @p buf) and returns the total bytes the
 * frame occupied — call again at buf + N to parse a back-to-back stream.
 * Returns a negative REMAPPR_SPI_LINK_E_* code on a short buffer, an
 * over-length len field, or a CRC failure.
 */
int remappr_spi_link_decode(const uint8_t *buf, size_t buf_len,
			    struct remappr_spi_link_frame *f);

/* ---- payload serializers ---------------------------------------------------
 * The fixed control payloads, byte-exact (§12 field-by-field rule). The
 * encode_* frame helpers below use them, and so does any caller that queues a
 * PAYLOAD for a transport which frames it later (the coprocessor's outbound
 * queue, the main side's send path) — one layout definition, no hand-rolled
 * copies that the codec tests would not see drift. */

#define REMAPPR_SPI_LINK_VERSION_PL_LEN      4U /**< min u8 | max u8 | caps u16 LE */
#define REMAPPR_SPI_LINK_CREDITS_PL_LEN      4U /**< input u16 LE | ctrl u16 LE */
#define REMAPPR_SPI_LINK_SHORT_ID_PL_LEN     2U /**< short_id u16 LE */
#define REMAPPR_SPI_LINK_ERR_COUNTERS_PL_LEN 8U /**< mic u32 | chan u16 | resync u16, LE */

void remappr_spi_link_put_version(uint8_t pl[REMAPPR_SPI_LINK_VERSION_PL_LEN],
				  const struct remappr_spi_link_version *v);
void remappr_spi_link_put_credits(uint8_t pl[REMAPPR_SPI_LINK_CREDITS_PL_LEN],
				  const struct remappr_spi_link_credits *c);
void remappr_spi_link_put_short_id(uint8_t pl[REMAPPR_SPI_LINK_SHORT_ID_PL_LEN],
				   uint16_t short_id);
void remappr_spi_link_put_err_counters(
	uint8_t pl[REMAPPR_SPI_LINK_ERR_COUNTERS_PL_LEN],
	const struct remappr_spi_link_err_counters *ec);

/* ---- version handshake ---------------------------------------------------- */

/** Encode a VERSION frame carrying @p v. */
int remappr_spi_link_encode_version(uint8_t *out, size_t out_cap, uint8_t seq,
				    const struct remappr_spi_link_version *v);

/** Parse a decoded VERSION frame's payload into @p v. */
int remappr_spi_link_parse_version(const struct remappr_spi_link_frame *f,
				   struct remappr_spi_link_version *v);

/**
 * Pick the highest wire version both ends speak: the largest V with
 * local.min <= V <= local.max and remote.min <= V <= remote.max. Returns that
 * version (>0) or -1 when the supported ranges do not overlap (link held down,
 * §36). @p out_caps, if non-NULL, receives the AND of both capability maps.
 */
int remappr_spi_link_negotiate(const struct remappr_spi_link_version *local,
			       const struct remappr_spi_link_version *remote,
			       uint16_t *out_caps);

/* ---- credit accounting (§14 flow control) --------------------------------- */

/** Seed every class window to zero. */
void remappr_spi_link_credits_init(struct remappr_spi_link_credits *c);

/** Add @p n credits to class @p cls (saturating at u16). No-op on bad class. */
void remappr_spi_link_credits_add(struct remappr_spi_link_credits *c,
				  uint8_t cls, uint16_t n);

/**
 * Spend one credit of class @p cls. Returns true and decrements when a credit
 * was available; false (no decrement) when the window is empty — the caller
 * then drops-oldest on the input class or waits on the control class (§14).
 */
bool remappr_spi_link_credits_take(struct remappr_spi_link_credits *c,
				   uint8_t cls);

/** Encode a CREDITS frame advertising the current windows in @p c. */
int remappr_spi_link_encode_credits(uint8_t *out, size_t out_cap, uint8_t seq,
				    const struct remappr_spi_link_credits *c);

/** Parse a decoded CREDITS frame's payload into @p c. */
int remappr_spi_link_parse_credits(const struct remappr_spi_link_frame *f,
				   struct remappr_spi_link_credits *c);

/* ---- v3 read-back replies (§4.3) ------------------------------------------ */

/** Encode a SHORT_ID reply carrying the coproc's assigned short-id
 *  (0 = unassigned). */
int remappr_spi_link_encode_short_id(uint8_t *out, size_t out_cap, uint8_t seq,
				     uint16_t short_id);

/** Parse a decoded SHORT_ID reply into @p short_id. */
int remappr_spi_link_parse_short_id(const struct remappr_spi_link_frame *f,
				    uint16_t *short_id);

/** Encode an ERR_COUNTERS reply carrying @p ec. */
int remappr_spi_link_encode_err_counters(uint8_t *out, size_t out_cap,
					 uint8_t seq,
					 const struct remappr_spi_link_err_counters *ec);

/** Parse a decoded ERR_COUNTERS reply into @p ec. */
int remappr_spi_link_parse_err_counters(const struct remappr_spi_link_frame *f,
					struct remappr_spi_link_err_counters *ec);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SPI_LINK_H_ */
