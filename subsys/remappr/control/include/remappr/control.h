/*
 * Remappr control protocol — request/response dispatch (architecture plan §18).
 *
 * The control path (app <-> firmware config/debug/update) is separate from the
 * fast HID path. This is the transport-agnostic command core: it parses one
 * request frame and builds one response frame, driving the dual-slot config
 * store (§19) and, on commit, an activation callback that decodes the new blob
 * into the engine. Transports (vendor HID, BLE GATT, dongle bridge) just move
 * frames in and out — see subsys/remappr/control.
 *
 * Pure C, no Zephyr dependency, so the protocol logic is unit-tested on
 * native_sim end-to-end (push -> commit -> activate) with a RAM-backed store.
 *
 * Frame layout (little-endian):
 *   request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]
 *   response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONTROL_H_
#define REMAPPR_CONTROL_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/wire_constants.h>
#include <remappr/config_store.h>
#include <remappr/profile_slots.h>
#include <remappr/relay_stats.h>
#include <remappr/input_layout.h>
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
#include <remappr/diagnostics.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* PROTO_MIN is PINNED at 1 for every PROTO_MAX >= 2 build (RUCP §7.1/§11.1): the
 * always-legacy first GET_DEVICE_INFO call is the permanent bootstrap floor, so a
 * host can always discover proto_max in plain v1 framing. PROTO_MAX 2 = the device
 * also speaks the universal (0xE2/UCH) request-response protocol (RUCP, see
 * docs/protocols/universal-request-response-protocol.md). A host learns this from the
 * unchanged 16-byte GET_DEVICE_INFO reply and only then may emit 0xE2 frames. */
#define REMAPPR_CONTROL_PROTO_MIN 1
#define REMAPPR_CONTROL_PROTO_MAX 2

#define REMAPPR_CONTROL_REQ_HDR_LEN  4
#define REMAPPR_CONTROL_RESP_HDR_LEN 6

/** Command set (§18, M3 minimal: device info + config read/write/commit). */
enum remappr_control_cmd {
	REMAPPR_CMD_GET_DEVICE_INFO    = 0x01,
	REMAPPR_CMD_GET_SCHEMA_VERSION = 0x02,
	/* Feature-capability bitmask (enum remappr_control_cap) so the app can
	 * discover which optional verbs this node actually serves before using
	 * them. Always available; reflects which handlers are wired. */
	REMAPPR_CMD_GET_CAPABILITIES   = 0x03, /* data: u32 cap bitmask (LE) */

	/* Universal (RUCP §7) discovery verbs in the COMMON namespace. Served ONLY
	 * through the 0xE2/UCH router (remappr_control_dispatch_universal); they are
	 * deliberately ABSENT from the legacy flat switch (control.c default-denies
	 * them), so a v1-framed request carrying these numbers gets ERR_CMD (§5.2).
	 * They sit in the 0x01..0x7F legacy-response range but are never ambiguous on
	 * the wire because they are only interpreted under a known UCH namespace. */
	REMAPPR_CMD_GET_PERSONALITY_MAP = 0x04, /* role/personality/hw-caps (§7.2) */
	REMAPPR_CMD_GET_MANIFEST        = 0x05, /* runtime verb manifest TLV (§7.3) */
	REMAPPR_CMD_GET_LIMITS          = 0x06, /* frame/chunk/pipelining (§7.4)    */
	REMAPPR_CMD_SUBSCRIBE_EVENTS    = 0x07, /* event subscription (§7.5; Phase 2) */
	REMAPPR_CMD_UNSUBSCRIBE         = 0x08, /* (§7.5; Phase 2)                  */
	/* Firmware-owned link/latency-profile knob ranges (§8, N6) so the app's
	 * profile UI cannot offer an out-of-range value. COMMON, 0xE2/UCH-only,
	 * always available. data: [u8 knob_count] then per knob {u32 min, u32 max}
	 * LE in knob-id order (enum remappr_link_profile_knob). */
	REMAPPR_CMD_GET_LINK_LIMITS     = 0x09,

	/* Firmware update routes (firmware update plan, phase 1a). FW_GET_INFO:
	 * open read, 0xE2/UCH-only, every image; arg u16 offset, data { u16 total,
	 * the record list from that offset } (remappr/bootloader.h). ENTER_BOOTLOADER:
	 * owner-sealed + mutating; arg u8 route index + "DFU!"; replies OK, then
	 * reboots into that route ~200 ms later. ERR_CMD without CONFIG_REMAPPR_BOOTLOADER. */
	REMAPPR_CMD_FW_GET_INFO         = 0x0A,
	REMAPPR_CMD_ENTER_BOOTLOADER    = 0x0B,
	/* The identity block (remappr/identity.h): the same bytes the USB control
	 * interface answers as its Feature report, for every other transport (BLE,
	 * the dongle relay, the node bus). COMMON, 0xE2/UCH-only, open read. */
	REMAPPR_CMD_GET_IDENTITY        = 0x0C,

	REMAPPR_CMD_WRITE_CONFIG_BEGIN = 0x10,
	REMAPPR_CMD_WRITE_CONFIG_CHUNK = 0x11,
	REMAPPR_CMD_VALIDATE_CONFIG    = 0x12,
	REMAPPR_CMD_COMMIT_CONFIG      = 0x13,
	REMAPPR_CMD_ROLLBACK_CONFIG    = 0x14,
	REMAPPR_CMD_READ_CONFIG_CHUNK  = 0x15,

	/* Universal config-introspection verbs (0xE2/UCH-only, §7.6) — also absent
	 * from the legacy flat switch. */
	REMAPPR_CMD_QUERY_STAGE_OFFSET  = 0x16, /* data: u32 stage_off (resume)     */
	REMAPPR_CMD_GET_CONFIG_METADATA = 0x17, /* arg: u8 which (0=active,1=staged) */

	/* Device/system management (COMMON, 0x18..). UNPAIR_RADIO forgets the bonded
	 * dongle and re-arms for a fresh pair (P1 node re-pair, docs/node-repair-
	 * design.md), so a node can move to a replacement dongle with no debugger.
	 * Owner-sealed + mutating: it is served only inside a §19 sealed envelope and
	 * reports ERR_AUTH in plaintext. Available only when an unpair hook is wired
	 * via remappr_control_set_unpair(); otherwise reports ERR_CMD. No args. */
	REMAPPR_CMD_UNPAIR_RADIO       = 0x18,

	/* remappr-slot update transfer (firmware update plan, phase 2;
	 * remappr/bootloader.h enum remappr_fw_op). FW_BEGIN, FW_APPLY and FW_CONFIRM
	 * are owner-sealed + mutating; FW_WRITE, FW_STATUS and FW_ABORT are open (the
	 * MCUboot signature is the integrity check). ERR_CMD without
	 * CONFIG_REMAPPR_FW_SLOT. */
	REMAPPR_CMD_FW_BEGIN           = 0x19,
	REMAPPR_CMD_FW_WRITE           = 0x1A,
	REMAPPR_CMD_FW_STATUS          = 0x1B,
	REMAPPR_CMD_FW_APPLY           = 0x1C,
	REMAPPR_CMD_FW_CONFIRM         = 0x1D,
	REMAPPR_CMD_FW_ABORT           = 0x1E,

	/* BLE multi-host profile slots (§13, M6). Available only when a profile
	 * manager is wired via remappr_control_set_profiles(); otherwise these
	 * report REMAPPR_CTRL_ERR_CMD like any unknown command. */
	REMAPPR_CMD_GET_PROFILE_STATUS = 0x20,
	REMAPPR_CMD_SELECT_PROFILE     = 0x21, /* arg: u8 slot index */
	REMAPPR_CMD_CLEAR_PROFILE      = 0x22, /* arg: u8 slot index */

	/* RGB lighting (§7/§18, M10). Available only when an RGB handler is wired
	 * via remappr_control_set_rgb_handler(); otherwise reports ERR_CMD. The
	 * firmware owns the epoch clock, so the app sends only the effect state. */
	REMAPPR_CMD_SET_RGB            = 0x30, /* arg: effect,hue,sat,val,speed */
	/* 0x31 GET_RGB_STATE / 0x32 SET_PER_KEY are spec-reserved (§5.7), unbuilt. */
	REMAPPR_CMD_HAPTIC_PULSE       = 0x33, /* arg: effect,intensity,u16 duration_ms */
	REMAPPR_CMD_SET_DISPLAY        = 0x34, /* arg: DISPLAY_DATA body (slot,flags,len,text) */

	/* Runtime layer control (§28, M12.4). Available only when layer ops are
	 * wired via remappr_control_set_layer_ops(); otherwise report ERR_CMD.
	 * Layers/macros/encoders are otherwise carried in the config blob — these
	 * verbs are the live, app-driven layer switch the engine supports now. */
	REMAPPR_CMD_SET_BASE_LAYER     = 0x40, /* arg: u8 layer index */
	REMAPPR_CMD_GET_LAYER_STATE    = 0x41, /* data: u8 base,active,count */

	/* Layer/position capacity so the app knows how many layers it may fill and
	 * how many positions exist (RUCP §5.3/§5.4, KEYBOARD ns). Read-only,
	 * plaintext-open, 0xE2-only. Available only when keymap ops are wired
	 * (remappr_control_set_keymap_ops with a bounds fn); otherwise ERR_CMD.
	 *   data: u8 max_layers | u8 active_layers | u16 num_positions (LE) */
	REMAPPR_CMD_GET_KEYMAP_BOUNDS  = 0x42,

	/* Physical key layout so the app can render the board (RUCP §5.3, KEYBOARD
	 * ns). Read-only, plaintext-open, served ONLY via the 0xE2/UCH router (absent
	 * from the legacy flat switch). Chunked like READ_CONFIG_CHUNK so it scales to
	 * any keyboard from a fixed one-frame buffer. Available only when keymap ops
	 * are wired via remappr_control_set_keymap_ops(); otherwise reports ERR_CMD.
	 *   arg : u16 start  (first position index; absent/short => 0)
	 *   data: u16 total | u16 start | u8 count | count x keymap_pos (16 B each, LE)
	 * The host re-issues with start += count until start >= total. */
	REMAPPR_CMD_GET_KEY_LAYOUT     = 0x43,

	/* Host input method used to type a &unicode codepoint (§5.2-E, KEYBOARD
	 * ns). There is no HID report carrying a codepoint, so the node types a
	 * per-OS keystroke sequence and the host must already be configured for
	 * the selected method — which the device cannot detect, hence a setting.
	 * Available only when unicode ops are wired
	 * (remappr_control_set_unicode_ops); otherwise ERR_CMD.
	 *   data: u8 mode | u8 supported  (see REMAPPR_CONTROL_UNICODE_*_LEN) */
	REMAPPR_CMD_GET_UNICODE_MODE   = 0x44,
	/* Select it. Sealed + mutating; persisted by the node, so it survives a
	 * reboot. arg: u8 mode. An unsupported mode reports ERR_ARG. */
	REMAPPR_CMD_SET_UNICODE_MODE   = 0x45,

	/* The behaviors this image builds and the ones the active keymap uses but
	 * the image lacks (KEYBOARD ns), so a host can grey out what the device
	 * cannot do and show which keys do nothing. Read-only, plaintext-open,
	 * 0xE2-only, paged like GET_KEY_LAYOUT. Available only when keymap ops
	 * wire behaviors(); otherwise ERR_CMD.
	 *   arg : u8 start (first entry; absent => 0)
	 *   data: u8 total | u8 start | u8 count | u16 inert_cells, then count x
	 *         u8 id | u8 flags | u8 missing | u8 name_len | name
	 * (layout and flags: remappr/behavior_info.h). The host re-issues with
	 * start += count until start >= total. */
	REMAPPR_CMD_GET_BEHAVIORS      = 0x46,

	/* The limits every config table is bound by (KEYBOARD ns), so a host can
	 * fit an edit before it pushes it. Read-only, plaintext-open, 0xE2-only,
	 * paged. Available only when keymap ops wire table_limits(); otherwise
	 * ERR_CMD (old firmware: limits unknown, not zero).
	 *   arg : u16 start (first record; absent => 0)
	 *   data: u8 version(=1) | u16 total | u16 start | u16 count, then count x
	 *         u8 length(=8) | u8 table | u8 resource | u8 unit | u8 kind | u32 max
	 * (ids and layout: remappr/table_limits.h). The host re-issues with
	 * start += count until start >= total. */
	REMAPPR_CMD_GET_TABLE_LIMITS   = 0x47,

	/* Which concrete operations of a generic behavior the image can run (e.g.
	 * the peripheral kinds behind &peripheral), which the output flags of
	 * GET_BEHAVIORS cannot tell apart. Same framing and availability rule as
	 * GET_TABLE_LIMITS, with op_support():
	 *   data: u8 version(=1) | u16 total | u16 start | u16 count, then count x
	 *         u8 length(=8) | u8 domain | u8 op | u8 flags | u8 missing |
	 *         u16 arg_min | u16 arg_max */
	REMAPPR_CMD_GET_OP_SUPPORT     = 0x48,

	/* Guarded config writes and protected data (COMMON, flat like the
	 * WRITE_CONFIG verbs; behavior-editing plan v3 §5). ERR_CMD without
	 * CONFIG_REMAPPR_CONTROL_PRESERVE (old firmware: legacy writes only).
	 * GET_CONFIG_REVISION is an open read:
	 *   data: u8 version(=1) | u8 flags (REMAPPR_CONFIG_REV_*) |
	 *         u32 config_version | u32 view_crc | u32 blob_len
	 * view_crc is the body CRC32 of the blob as READ_CONFIG_CHUNK returns it
	 * (secrets zeroed). The others are sealed + mutating, except the sealed
	 * read GET_PRIVATE_CALLS:
	 *   BEGIN_GUARDED arg: u32 base_version | u32 base_view_crc (0,0 = no
	 *     active config). ERR_CONFLICT when the active config differs; else
	 *     WRITE_CONFIG_BEGIN plus a preserve session.
	 *   PRESERVE_ADD arg: u8 kind (1 private macro, 2 cluster key) | u8 0 |
	 *     u16 source (active macro index; 0 for the key) | u32 dst_off (new
	 *     blob offset of the first secret byte) | u16 len. Before the first
	 *     chunk, ascending dst_off. The host sends zeros there and a header
	 *     CRC over those zeros; the device fills them and fixes the CRC.
	 *   PRESERVE_MAP arg: u16 start | k x u16 new index (old -> new macro
	 *     index for carried CALL steps; 0xFFFF deleted: the call becomes
	 *     WAIT 0). Before the first chunk.
	 *   GET_PRIVATE_CALLS arg: u16 private macro index; data: u8 n | n x u16
	 *     macro indices it calls (ascending, distinct).
	 * COMMIT of a guarded write re-checks the base (ERR_CONFLICT) and where
	 * each secret landed; ANY write leaving a secret blank is refused with
	 * ERR_PROTECTED. */
	REMAPPR_CMD_GET_CONFIG_REVISION        = 0x49,
	REMAPPR_CMD_WRITE_CONFIG_BEGIN_GUARDED = 0x4A,
	REMAPPR_CMD_PRESERVE_ADD               = 0x4B,
	REMAPPR_CMD_PRESERVE_MAP               = 0x4C,
	REMAPPR_CMD_GET_PRIVATE_CALLS          = 0x4D,

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	/* Read-only diagnostics snapshot (§20, Phase H). Available only when a
	 * source is wired via remappr_control_set_diag_source(); otherwise reports
	 * ERR_CMD. Stays open (no auth) under the §19 control auth. Its own 0x50
	 * range keeps the observability verbs grouped and out of the config range. */
	REMAPPR_CMD_GET_DIAGNOSTICS    = 0x50, /* data: remappr_diagnostics frame */
#endif

	/* Read-only error counters (§20 observability, 0x50 range). The v2
	 * diagnostics frame has no headroom left (56 of 58 payload bytes), so the
	 * counters take their own verb instead of a frame v3. Available only when
	 * a source is wired via remappr_control_set_err_counters_source();
	 * otherwise reports ERR_CMD. Open (no auth) like GET_DIAGNOSTICS.
	 *   data: u8 version(=1) | u8 flags (bit0 radio counters valid) |
	 *         u32 mic_fail | u16 tx_chan_fail | u16 link_resync (LE) */
	REMAPPR_CMD_GET_ERROR_COUNTERS = 0x51,

	/* Report-rate limits + selector (§7.4, 0x50 observability range). Available
	 * only when a node wires remappr_control_set_rate_ops(); else ERR_CMD.
	 * GET_RATE_LIMITS is an open read (caps + supported-rate mask + current);
	 * SET_REPORT_RATE is sealed + mutating — the core clamps the desired u16 Hz
	 * to min(USB, radio) and a supported step, applies it, and echoes the rate. */
	REMAPPR_CMD_GET_RATE_LIMITS    = 0x52, /* data: rate-limits frame (8 B)       */
	REMAPPR_CMD_SET_REPORT_RATE    = 0x53, /* arg: u16 desired_hz; data: u16 applied */

	/* Cluster diagnostics (§N4b-3, 0x50 observability range): this node's cluster
	 * role plus each node-bus peer's advertised role status. Its own verb — the
	 * GET_DIAGNOSTICS v2 frame has no headroom. Available only when a source is
	 * wired via remappr_control_set_cluster_diag_source(); else ERR_CMD. Open read
	 * (no auth), like GET_DIAGNOSTICS. data: remappr_control_cluster_diag frame. */
	REMAPPR_CMD_GET_CLUSTER_DIAG   = 0x54,

	/* Relayed request timing (link speed plan S3, 0x50 observability range):
	 * one leg's latency counters, subsys/remappr/relay_timing/include/remappr/relay_timing.h. Served only
	 * with CONFIG_REMAPPR_RELAY_TIMING (off in release); else ERR_CMD. Open
	 * read (no auth). arg: u8 leg | u8 flags (bit0 clear after reading);
	 * data: REMAPPR_RELAY_TIMING_LEN bytes. */
	REMAPPR_CMD_GET_RELAY_TIMING   = 0x55,

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* Control-plane auth handshake (§19, Phase I). Always reachable in the
	 * clear so a host can open a session; the mutating verbs above are then
	 * accepted only inside a sealed envelope (remappr_control_dispatch_sealed)
	 * proving possession of the bonded identity. A 32-byte X25519 public key
	 * each way fits one 64-byte control frame. */
	REMAPPR_CMD_CONTROL_AUTH_BEGIN  = 0x60, /* data: 32-byte device pubkey   */
	REMAPPR_CMD_CONTROL_AUTH_FINISH = 0x61, /* arg:  32-byte host pubkey     */
#endif
};

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* The §19 auth verbs are also mirrored in wire_constants.h for the pure relay
 * (dongle_hub) that peeks a handshake without linking the control core — tie
 * the two so they cannot drift. */
_Static_assert(REMAPPR_CMD_CONTROL_AUTH_BEGIN == REMAPPR_WIRE_CMD_AUTH_BEGIN &&
		       REMAPPR_CMD_CONTROL_AUTH_FINISH == REMAPPR_WIRE_CMD_AUTH_FINISH,
	       "control auth verbs must match wire_constants.h");
#endif

/** Feature-capability bits reported by GET_CAPABILITIES (append only). These
 *  are control-verb capabilities, distinct from the node-bus HELLO caps
 *  (enum remappr_node_cap). */
enum remappr_control_cap {
	REMAPPR_CTRL_VERB_CAP_CONFIG   = 1u << 0, /* config read/write/commit (always) */
	REMAPPR_CTRL_VERB_CAP_PROFILES = 1u << 1, /* BLE profile slots wired           */
	REMAPPR_CTRL_VERB_CAP_RGB      = 1u << 2, /* SET_RGB handler wired             */
	REMAPPR_CTRL_VERB_CAP_LAYERS   = 1u << 3, /* runtime layer ops wired           */
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	REMAPPR_CTRL_VERB_CAP_DIAGNOSTICS = 1u << 4, /* GET_DIAGNOSTICS source wired   */
#endif
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	REMAPPR_CTRL_VERB_CAP_AUTH     = 1u << 5, /* control-plane auth session wired   */
#endif
	REMAPPR_CTRL_VERB_CAP_KEYMAP   = 1u << 6, /* GET_KEY_LAYOUT keymap ops wired   */
	REMAPPR_CTRL_VERB_CAP_PAIRING  = 1u << 7, /* UNPAIR_RADIO unpair hook wired    */
	REMAPPR_CTRL_VERB_CAP_HAPTIC   = 1u << 8, /* HAPTIC_PULSE handler wired        */
	REMAPPR_CTRL_VERB_CAP_DISPLAY  = 1u << 9, /* SET_DISPLAY handler wired         */
	REMAPPR_CTRL_VERB_CAP_ERR_COUNTERS = 1u << 10, /* GET_ERROR_COUNTERS wired      */
	REMAPPR_CTRL_VERB_CAP_MOUSE    = 1u << 11, /* MOUSE-namespace ops wired (§5.4) */
	REMAPPR_CTRL_VERB_CAP_CLUSTER_DIAG = 1u << 12, /* GET_CLUSTER_DIAG source wired */
	REMAPPR_CTRL_VERB_CAP_UNICODE  = 1u << 14, /* unicode input-method ops wired  */
	REMAPPR_CTRL_VERB_CAP_JOYSTICK = 1u << 15, /* JOYSTICK-namespace ops wired    */
	REMAPPR_CTRL_VERB_CAP_SENSOR   = 1u << 16, /* SENSOR-namespace ops wired      */
	/* SUBSCRIBE_EVENTS/UNSUBSCRIBE (§7.5) are discovered via the manifest, not a
	 * capability bit — 1u << 13 is reserved for a future per-event-class cap. */
};

/** GET_LAYER_STATE data length: base + active + count. */
#define REMAPPR_CONTROL_LAYER_STATE_LEN 3

/** SET_RGB argument length: effect + hue + sat + val + speed. */
#define REMAPPR_CONTROL_SET_RGB_ARGLEN 5

/** HAPTIC_PULSE argument length: effect + intensity + u16 duration_ms LE
 *  (== the HAPTIC_TRIGGER wire body, REMAPPR_HAPTIC_TRIGGER_LEN — kept as a
 *  literal so control.h does not pull in haptic.h). */
#define REMAPPR_CONTROL_HAPTIC_ARGLEN 4

/** SET_DISPLAY minimum argument length: the DISPLAY_DATA fixed header
 *  slot + flags + len before the variable text (== REMAPPR_DISPLAY_WIRE_MIN). */
#define REMAPPR_CONTROL_DISPLAY_MIN_ARGLEN 3

/** GET_ERROR_COUNTERS data length: version + flags + u32 mic_fail +
 *  u16 tx_chan_fail + u16 link_resync. */
#define REMAPPR_CONTROL_ERR_COUNTERS_LEN 10

/** GET_ERROR_COUNTERS relay tail: one u16 LE per enum remappr_relay_stat, in
 *  enum order, APPENDED after the 10-byte body when
 *  REMAPPR_CONTROL_ERR_F_RELAY_VALID is set (no version bump — a reader that
 *  stops at byte 10 is unaffected). The whole reply still fits one response
 *  payload (10 + 32 = 42 <= 58). */
#define REMAPPR_CONTROL_ERR_RELAY_TAIL_LEN (2U * REMAPPR_RELAY_STAT_COUNT)

/** GET_ERROR_COUNTERS flags (data byte 1). */
#define REMAPPR_CONTROL_ERR_F_RADIO_VALID 0x01 /* radio counters populated */
#define REMAPPR_CONTROL_ERR_F_RELAY_VALID 0x02 /* relay tail appended      */

/** Error-counter snapshot a wired source fills for GET_ERROR_COUNTERS (§20).
 *  radio_valid = false when the radio counters are unreadable on this build
 *  (no radio, or the split-tier SPI backend where they live on the radio
 *  coprocessor) — the counters then encode as 0 with the flag clear.
 *  relay_valid = false likewise leaves the relay tail out of the reply. */
struct remappr_control_err_counters {
	bool     radio_valid;
	uint32_t mic_fail;       /* AEAD MIC failures on the radio session   */
	uint16_t tx_chan_fail;   /* on-link unACKed uplinks (§16 CHAN_FAIL)  */
	uint16_t link_resync;    /* LINKED sessions torn back to SEARCHING   */
	bool     relay_valid;
	uint16_t relay[REMAPPR_RELAY_STAT_COUNT]; /* RUCP §6 relay outcomes  */
};

/* ---- GET_CLUSTER_DIAG (§N4b-3) ------------------------------------------------
 * The local node's cluster role plus each node-bus peer's advertised role status
 * (from the §N4b-2 HELLO caps + HEARTBEAT ROLE_STATUS tail). Its own verb because
 * the GET_DIAGNOSTICS v2 frame has no headroom (56 of 58 bytes). */

/** GET_CLUSTER_DIAG wire sizes: a fixed header (version | local_role | local_flags
 *  | u16 local_term | peer_count) then peer_count peer entries. The peer cap keeps
 *  the reply inside one control response payload (6 + 8*5 = 46 <= 58). */
#define REMAPPR_CONTROL_CLUSTER_DIAG_HDR_LEN   6
#define REMAPPR_CONTROL_CLUSTER_DIAG_PEER_LEN  5
#define REMAPPR_CONTROL_CLUSTER_DIAG_MAX_PEERS 8

/** §N4c mode-A RX drop-counter tail, APPENDED after the peer entries (no version
 *  bump — a reader stops at peer_count and skips it): u32 no_node | u32 oob, both
 *  little-endian. Present only when the source reports mode-A counters. Total reply
 *  still fits one response payload (6 + 8*5 + 8 = 54 <= 58). */
#define REMAPPR_CONTROL_CLUSTER_DIAG_TAIL_LEN  8

/** GET_CLUSTER_DIAG per-peer flag bits (peer entry byte 0). */
#define REMAPPR_CONTROL_CLUSTER_PEER_F_READY 0x01 /* the node-bus port reached READY */
#define REMAPPR_CONTROL_CLUSTER_PEER_F_SEEN  0x02 /* a ROLE_STATUS tail was parsed    */

/** One node-bus peer in the cluster-diagnostics snapshot. */
struct remappr_control_cluster_peer {
	uint8_t  role;      /* 1 = coordinator, 0 = follower */
	uint16_t term;      /* peer election term (0 without election) */
	uint8_t  hb_flags;  /* node-bus HEARTBEAT status flags, last seen */
	bool     ready;     /* the port reached READY (peer is live) */
	bool     seen;      /* a ROLE_STATUS tail was parsed at least once */
};

/** Cluster-diagnostics snapshot a wired source fills for GET_CLUSTER_DIAG. local_*
 *  describe THIS node; peers[0..peer_count) mirror this node's node-bus ports. */
struct remappr_control_cluster_diag {
	uint8_t  local_role;   /* 1 = coordinator, 0 = follower */
	uint8_t  local_flags;  /* reserved 0 (BUSY etc. once election lands) */
	uint16_t local_term;   /* reserved 0 until election */
	uint8_t  peer_count;
	struct remappr_control_cluster_peer peers[REMAPPR_CONTROL_CLUSTER_DIAG_MAX_PEERS];
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A RX drop counters (coordinator); appended after the peers. */
	uint32_t modea_drops_no_node;
	uint32_t modea_drops_oob;
#endif
};

/* ---- RUCP §7.5 event subscription (SUBSCRIBE_EVENTS / UNSUBSCRIBE) -------------
 * A host selects event classes with SUBSCRIBE_EVENTS; the device then pushes each
 * subscribed class as an unsolicited UCH(EVENT) frame (UCH flags bit1). */

/** Event classes: the u32 bitmask SUBSCRIBE_EVENTS selects and the device honours.
 *  Append-only; a set bit = a class the device can push as an event. */
enum remappr_control_event_class {
	REMAPPR_CONTROL_EVT_CLASS_ROLE = 1u << 0, /* cluster role transitions (§N4b-3) */
	/* Cluster membership (NS_CLUSTER events, universal device model §7.1). */
	REMAPPR_CONTROL_EVT_CLASS_CLUSTER = 1u << 1,
};

/** The event classes THIS build can emit — a SUBSCRIBE mask is AND-ed with it. */
#define REMAPPR_CONTROL_EVENT_CLASSES_SUPPORTED                                    \
	(REMAPPR_CONTROL_EVT_CLASS_ROLE |                                          \
	 (IS_ENABLED(CONFIG_REMAPPR_CONTROL_NS_CLUSTER) ? REMAPPR_CONTROL_EVT_CLASS_CLUSTER \
							: 0U))

/** Event id in the UCH(EVENT) inner header (event_id | seq | u16 len | payload). */
enum remappr_control_event_id {
	REMAPPR_CONTROL_EVENT_ROLE = 0x01, /* payload: u8 role | u8 flags | u16 term LE */
};

/** UCH(EVENT) inner header length (event_id | seq | u16 len) and the ROLE payload. */
#define REMAPPR_CONTROL_EVENT_HDR_LEN  4
#define REMAPPR_CONTROL_EVENT_ROLE_LEN 4

/** GET_KEY_LAYOUT (§5.3) wire sizes: per-chunk header (u16 total | u16 start |
 *  u8 count) and one position entry (u16 keycode | u16 x | u16 y | u16 w |
 *  u16 h | u16 rot | u16 rotx | u16 roty) — top-left + size + rotation pivot. */
#define REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN   5
#define REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN 16

/** GET_KEYMAP_BOUNDS (§5.4) data: u8 max_layers | u8 active_layers |
 *  u16 num_positions. */
#define REMAPPR_CONTROL_KEYMAP_BOUNDS_LEN 4

/* ---- Universal request-response protocol (RUCP) — transport-agnostic core ----
 * See docs/protocols/universal-request-response-protocol.md. A universal frame is
 * [0xE2][UCH:8][inner], where the inner frame is the existing request/response
 * above, byte-for-byte. The UCH gives each personality its own namespace and
 * carries a host correlation id + target node. Phase 1 is direct-attach only
 * (target_node == 0); the dongle relay and new personality namespaces are later
 * phases. These symbols are always compiled — plaintext discovery works without
 * the control-auth option; only the sealed path is gated by it. */

/* Layer-0 transport demux tag for a universal (UCH-wrapped) frame (§4.1); joins
 * 0xE0 (event) / 0xE1 (sealed) in the byte-0 demux family. Value from
 * wire_constants.h (single source of truth). */
#define REMAPPR_CONTROL_UNIVERSAL_TAG REMAPPR_WIRE_UNIVERSAL_TAG

/*
 * Transport frame tag (host<->device) marking a SEALED control envelope, so one
 * report stream carries both plaintext frames (byte 0 = command id, 0x01..0x7F)
 * and sealed envelopes. 0xE1 collides with neither a command id nor the
 * transport event tag (0xE0): a transport strips it and routes the rest to
 * remappr_control_dispatch_sealed(), and prepends it to a sealed reply.
 * Plaintext frames carry no tag. Always compiled (a wire-format constant): the
 * relay target-rewrite path inspects it to leave §6.3 sealed relay frames
 * untouched even on a no-auth (plaintext-relay-only) node.
 */
#define REMAPPR_CONTROL_SEALED_TAG REMAPPR_WIRE_SEALED_TAG

/* UCH layout + flags — aliases of the wire_constants.h single source. */
#define REMAPPR_UCH_LEN             REMAPPR_WIRE_UCH_LEN
#define REMAPPR_UCH_VERSION         REMAPPR_WIRE_UCH_VERSION
#define REMAPPR_UCH_REQUEST_ID_NONE REMAPPR_WIRE_UCH_REQUEST_ID_NONE

#define REMAPPR_UCH_FLAG_RESP       REMAPPR_WIRE_UCH_FLAG_RESP
#define REMAPPR_UCH_FLAG_EVENT      REMAPPR_WIRE_UCH_FLAG_EVENT
#define REMAPPR_UCH_FLAG_FRAG_MORE  REMAPPR_WIRE_UCH_FLAG_FRAG_MORE
#define REMAPPR_UCH_FLAG_FRAG_FIRST REMAPPR_WIRE_UCH_FLAG_FRAG_FIRST
/* bits4-7 reserved = 0 */

/* GET_LIMITS (§7.4) values on the firmware's fixed 64-byte control transport.
 * blob bytes/chunk are floored to the 16-byte flash quadword (STM32U5) so each
 * WRITE_CONFIG_CHUNK lands on a flash boundary. The legacy 0xE1 sealed path is
 * unchanged (32 blob bytes/chunk); these universal figures are smaller by the
 * UCH cost. */
#define REMAPPR_CONTROL_FRAME_CAP          64U
#define REMAPPR_CONTROL_BLOB_ALIGN         16U
#define REMAPPR_CONTROL_MAX_UNSEALED_CHUNK 48U /* universal unsealed (§9.1)     */
#define REMAPPR_CONTROL_MAX_SEALED_CHUNK   16U /* universal sealed, direct (§9.1) */
/* Requests a host may have in flight (§7.4 max_outstanding). This is the depth
 * of each transport's inbound request queue (control_inq.h), which drops the
 * OLDEST frame on overflow — so advertising more than it holds (the spec's
 * provisional 16) let a host pipelining to the advertised limit lose requests
 * silently. The queue is sized from this constant, so the two cannot drift. */
#define REMAPPR_CONTROL_MAX_OUTSTANDING    4U

/* GET_LIMITS feature bitmask (§7.4): a u32 appended after supports_fragmentation
 * advertising the optional behavior/timing features this build honors, so a host
 * can gate its config UI without probing. Append-only; a set bit = supported.
 * Pre-Phase-2 firmware omits the whole u32, which a host reads as all-zero (no
 * optional features) — so 0 is the correct "unknown/unsupported" default. */
#define REMAPPR_FEAT_HOLD_ON_RELEASE  (1U << 0) /* BHF bit4 hold-trigger-on-release */
#define REMAPPR_FEAT_CAPS_WORD_IDLE   (1U << 1) /* keymap caps_word_idle_ms         */
#define REMAPPR_FEAT_STICKY_RELEASE   (1U << 2) /* sticky one-shot release-after    */
#define REMAPPR_FEAT_MACRO_DEFAULTS   (1U << 3) /* macro default wait/tap ms        */
#define REMAPPR_FEAT_MATRIX_POLL      (1U << 4) /* runtime matrix poll period (§20) */
#define REMAPPR_FEAT_LAYER_TAIL_V3    (1U << 5) /* LAYER dlen>=24 timing tail        */
/* Tables and table versions added after the bits above (audit 2026-11 E #31): a
 * host writes one only to a device that sets its bit, so older firmware never
 * gets a table it would drop or refuse. Each bit is set only by an image that
 * applies the table. */
#define REMAPPR_FEAT_TBL_SLIDER       (1U << 6)  /* TBL_SLIDER (32) bindings          */
#define REMAPPR_FEAT_TBL_DISPLAY      (1U << 7)  /* TBL_DISPLAY (31) screens          */
#define REMAPPR_FEAT_TBL_POWER        (1U << 8)  /* TBL_POWER (30) timeouts           */
#define REMAPPR_FEAT_TBL_SENSOR_V2    (1U << 9)  /* TBL_SENSOR v2 (per-channel)       */
#define REMAPPR_FEAT_TBL_MOUSE_V3     (1U << 10) /* TBL_MOUSE v3 DPI stages           */
#define REMAPPR_FEAT_UNPAIR_ACTION    (1U << 11) /* a key / button may bind unpair   */
/* Keyboard usages 0x78..0xA7 (international, LANG, keyboard-page volume) reach
 * the host: REMAPPR_KBD_USAGE_MAX is 0xA7. Without the bit a build stops at
 * 0x77 and drops a key bound past it. No build carries usages 0xA8..0xDD, so a
 * host warns about those either way. */
#define REMAPPR_FEAT_KBD_EXT          (1U << 12)
/* Behavior families (lib/behavior/Kconfig): bit 13 says bits 14-20 are valid,
 * and each of those is set when the family is built in. A keyboard built
 * without one refuses a config that uses it, so a host greys it out. Firmware
 * without bit 13 has every family. Set only beside the KEYBOARD namespace, like
 * the engine features below. */
#define REMAPPR_FEAT_BEHAVIOR_FAMILIES (1U << 13)
#define REMAPPR_FEAT_TAP_HOLD          (1U << 14) /* mod-tap, layer-tap, auto-shift, TBL_POSHOLD */
#define REMAPPR_FEAT_COMBOS            (1U << 15) /* TBL_COMBO                          */
#define REMAPPR_FEAT_MACROS            (1U << 16) /* TBL_MACRO, dynamic record / play   */
#define REMAPPR_FEAT_SEQUENCES         (1U << 17) /* tap-dance, leader, TBL_LEADER      */
#define REMAPPR_FEAT_UNICODE           (1U << 18) /* Unicode keys                       */
#define REMAPPR_FEAT_CONDITIONALS      (1U << 19) /* TBL_CONDITIONAL                    */
#define REMAPPR_FEAT_KEY_OVERRIDES     (1U << 20) /* TBL_KEY_OVERRIDE                   */
/* TBL_PERSONALITY cluster_mode byte (docs/plans/universal-device-model.md §5.4). */
#define REMAPPR_FEAT_CLUSTER_MODE      (1U << 21)
/* TBL_PERSONALITY cluster_power byte (§5.8). */
#define REMAPPR_FEAT_CLUSTER_POWER     (1U << 22)
/* TBL_CLUSTER v2 with the side map (§5.3, §7.6). */
#define REMAPPR_FEAT_TBL_CLUSTER_V2    (1U << 23)
/* A TBL_MACRO step may CALL another macro (REMAPPR_MACRO_CALL), nested up to
 * CONFIG_REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH. Without it a host push with one is
 * refused. Set only beside the KEYBOARD namespace. */
#define REMAPPR_FEAT_MACRO_CALL        (1U << 24)
/* Every bit of the behavior-family group (13-20). */
#define REMAPPR_FEAT_FAMILY_MASK                                              \
	(REMAPPR_FEAT_BEHAVIOR_FAMILIES | REMAPPR_FEAT_TAP_HOLD |             \
	 REMAPPR_FEAT_COMBOS | REMAPPR_FEAT_MACROS | REMAPPR_FEAT_SEQUENCES | \
	 REMAPPR_FEAT_UNICODE | REMAPPR_FEAT_CONDITIONALS |                   \
	 REMAPPR_FEAT_KEY_OVERRIDES)

/* The behavior-engine features: a device with the KEYBOARD namespace (the
 * engine) honors all of them; a mouse, joystick or dongle none. */
#define REMAPPR_CONTROL_FEATURES                                              \
	(REMAPPR_FEAT_HOLD_ON_RELEASE | REMAPPR_FEAT_CAPS_WORD_IDLE |         \
	 REMAPPR_FEAT_STICKY_RELEASE | REMAPPR_FEAT_MACRO_DEFAULTS |          \
	 REMAPPR_FEAT_MATRIX_POLL | REMAPPR_FEAT_LAYER_TAIL_V3 |              \
	 REMAPPR_FEAT_KBD_EXT)

/* §5.1 namespace registry (wire-frozen once shipped). The 1-byte UCH namespace
 * gives each personality its own collision-free 0x00..0x7F opcode space, so the
 * existing verb numbers are preserved verbatim under named namespaces. */
enum remappr_control_namespace {
	REMAPPR_NS_COMMON   = 0x00, /* lifecycle/config/auth/diag/discovery */
	REMAPPR_NS_KEYBOARD = 0x01,
	REMAPPR_NS_MOUSE    = 0x02,
	REMAPPR_NS_JOYSTICK = 0x03,
	REMAPPR_NS_AUDIO    = 0x04,
	REMAPPR_NS_LIGHTING = 0x05,
	REMAPPR_NS_PROFILES = 0x06,
	REMAPPR_NS_DONGLE   = 0x07,
	REMAPPR_NS_RADIO    = 0x08,
	/* Personality-neutral input verbs: the input layout of any device
	 * (docs/plans/input-layout-joystick-plan.md §2). */
	REMAPPR_NS_INPUT    = 0x09,
	/* Personality-neutral sensor settings, procedures and readings of any
	 * sensor class (docs/plans/sensor-settings-plan.md §3). */
	REMAPPR_NS_SENSOR   = 0x0A,
	/* Values the host pushes for the device's screens (display part design
	 * §4, lib/host_values/include/remappr/host_values.h). */
	REMAPPR_NS_HOST     = 0x0B,
	/* The node's cluster identity and members (docs/plans/universal-device-model.md
	 * §7.1, subsys/remappr/cluster/include/remappr/cluster_ns.h). */
	REMAPPR_NS_CLUSTER  = 0x0C,
	/* 0x0D-0x7F reserved (append-only); 0x80-0xFF never valid */
};

/* Universal Control Header (§4.2): 8 bytes, little-endian. The member is named
 * `ns` (not `namespace`, a C++ keyword). target_node/reserved are 16-bit LE; the
 * dispatcher reads them through byte helpers, never by dereferencing the members,
 * so the layout is portable. */
struct remappr_uch {
	uint8_t  uch_version;
	uint8_t  ns;
	uint8_t  flags;
	uint8_t  request_id;
	uint16_t target_node;
	uint16_t reserved; /* 0, except a FRAG response chain (§9.2) stamps the
			    * per-fragment sequence here: off 6 = frag_index,
			    * off 7 = frag_count (see control_frag.c). */
} __attribute__((packed));
_Static_assert(sizeof(struct remappr_uch) == REMAPPR_UCH_LEN,
	       "UCH must be 8 bytes (RUCP §4.2)");

enum remappr_control_status {
	REMAPPR_CTRL_OK           = 0,
	REMAPPR_CTRL_ERR_CMD      = 1, /* unknown command            */
	REMAPPR_CTRL_ERR_ARG      = 2, /* malformed args / length    */
	REMAPPR_CTRL_ERR_STATE    = 3, /* wrong staging state        */
	REMAPPR_CTRL_ERR_STORAGE  = 4, /* backend I/O failure        */
	REMAPPR_CTRL_ERR_INVALID  = 5, /* config failed validation   */
	REMAPPR_CTRL_ERR_VERSION  = 6, /* stale config_version       */
	REMAPPR_CTRL_ERR_ACTIVATE = 7, /* decode/activation failed   */
	REMAPPR_CTRL_ERR_AUTH     = 8, /* mutating verb needs a sealed,
					* possession-proven envelope (§19)   */
	REMAPPR_CTRL_ERR_CONFLICT = 9, /* guarded write: active config is
					* not the base the host read        */
	REMAPPR_CTRL_ERR_PROTECTED = 10, /* the config would blank a secret
					  * (private macro, cluster key)    */
};

/* GET_CONFIG_REVISION reply length and flags. */
#define REMAPPR_CONTROL_CONFIG_REVISION_LEN 14U
#define REMAPPR_CONFIG_REV_ACTIVE    (1U << 0) /* a config is active          */
#define REMAPPR_CONFIG_REV_GUARDED   (1U << 1) /* guarded/preserve writes     */
#define REMAPPR_CONFIG_REV_PROTECTED (1U << 2) /* active holds a secret       */

struct remappr_device_info {
	uint16_t schema_version;
	uint8_t  fw_major;
	uint8_t  fw_minor;
	uint8_t  fw_patch;
	uint16_t hw_rev;
	/* Universal discovery (RUCP §7.2): role (enum remappr_role), personality
	 * (enum remappr_personality), and the board hardware-capability bitmask
	 * (enum remappr_capability). These feed GET_PERSONALITY_MAP only — they are
	 * NOT part of the 16-byte GET_DEVICE_INFO reply, so its v1 layout is
	 * unchanged. Left zero (NODE / UNKNOWN / no caps) by callers that do not set
	 * them, which is a safe default. */
	uint8_t  role;
	uint8_t  personality;
	uint32_t hw_caps;
};

/**
 * Called after a successful COMMIT to activate the new config: decode @p blob
 * and hand the keymap to the engine (remappr_engine_set_keymap). Returns 0 on
 * success; non-zero maps to REMAPPR_CTRL_ERR_ACTIVATE.
 */
typedef int (*remappr_control_activate_fn)(void *user, const uint8_t *blob,
					   size_t len);

/**
 * Called after a SELECT_PROFILE / CLEAR_PROFILE command with the action bitmask
 * (enum remappr_pslot_action) the profile manager emitted, so the BLE host glue
 * can apply it (stop/disconnect/advertise/unbond) against the active slot. May
 * be NULL — the command still updates manager state and replies OK.
 */
typedef void (*remappr_control_profile_action_fn)(void *user, uint32_t action);

/** Runs SELECT_PROFILE (@p select true) or CLEAR_PROFILE on slot @p idx in the
 *  owner's context (its lock, its action path). 0 or a negative errno. */
typedef int (*remappr_control_profile_cmd_fn)(bool select, uint8_t idx);

/**
 * Called on a SET_RGB command with the decoded effect state (the firmware stamps
 * the epoch clock itself, so it is not on the wire). The glue applies it — e.g.
 * builds a remappr_rgb_sync and floods it via the §7 RGB service. @return 0 on
 * success; non-zero maps to REMAPPR_CTRL_ERR_INVALID (e.g. unknown effect).
 */
typedef int (*remappr_control_rgb_fn)(void *user, uint8_t effect, uint8_t hue,
				      uint8_t sat, uint8_t val, uint8_t speed);

/**
 * Called on a HAPTIC_PULSE command with the decoded trigger. The glue fires it
 * cluster-wide (remappr_haptic_fire: §7 HAPTIC_TRIGGER flood + self-apply).
 * @return 0 on success; non-zero maps to REMAPPR_CTRL_ERR_INVALID (e.g. an
 * unknown effect id).
 */
typedef int (*remappr_control_haptic_fn)(void *user, uint8_t effect,
					 uint8_t intensity,
					 uint16_t duration_ms);

/**
 * Called on a SET_DISPLAY command with the raw DISPLAY_DATA body (slot, flags,
 * len, text — the §7 wire form; the glue decodes it with
 * remappr_display_decode, so the control core stays display-agnostic) and
 * pushes it cluster-wide (remappr_oled_show). @return 0 on success; non-zero
 * maps to REMAPPR_CTRL_ERR_INVALID (bad slot / oversized text).
 */
typedef int (*remappr_control_display_fn)(void *user, const uint8_t *body,
					  uint16_t len);

/**
 * Fill @p out with a fresh error-counter snapshot for GET_ERROR_COUNTERS
 * (§20). Runs on the dispatch thread. @return 0 on success; non-zero maps to
 * ERR_STATE.
 */
typedef int (*remappr_control_err_counters_fn)(
	void *user, struct remappr_control_err_counters *out);

/**
 * Fill @p out with a fresh cluster-diagnostics snapshot for GET_CLUSTER_DIAG
 * (§N4b-3): this node's role plus each node-bus peer's status. Runs on the
 * dispatch thread. @return 0 on success; non-zero maps to ERR_STATE.
 */
typedef int (*remappr_control_cluster_diag_fn)(
	void *user, struct remappr_control_cluster_diag *out);

/**
 * Runtime layer control ops (§28). @p set_base switches the base layer and
 * returns 0 on success, non-zero for an out-of-range layer (-> ERR_ARG).
 * @p get_state reports the base layer, the effective active layer, and the
 * total layer count. Both run on the dispatch thread (the engine's thread).
 */
/** GET_UNICODE_MODE data length: mode + supported bitmask. */
#define REMAPPR_CONTROL_UNICODE_MODE_LEN 2
/** SET_UNICODE_MODE arg length: the mode byte. */
#define REMAPPR_CONTROL_SET_UNICODE_MODE_ARGLEN 1

/**
 * Unicode input-method ops (§5.2-E). @p get reports the selected method and a
 * bitmask of the ones this node can type (bit i = method i, so bit 0 is always
 * set: "off" is always available). @p set selects one and persists it; it
 * returns non-zero for a method the node does not support, which the verb maps
 * to ERR_ARG.
 */
struct remappr_control_unicode_ops {
	void (*get)(void *user, uint8_t *mode, uint8_t *supported);
	int  (*set)(void *user, uint8_t mode);
};

struct remappr_control_layer_ops {
	int  (*set_base)(void *user, uint8_t layer);
	void (*get_state)(void *user, uint8_t *base, uint8_t *active,
			  uint8_t *count);
};

/**
 * One physical key position for GET_KEY_LAYOUT (§5.3): what the key emits
 * (@p keycode, an RK_* HID usage — one keycode namespace, §5.3) and where it
 * sits + how big it is, so the app can render the board faithfully. @p x / @p y
 * are the keycap TOP-LEFT in 1/100 key-unit; @p w / @p h are its size in 1/100
 * key-unit (100 = 1.0u); @p rotation is in 1/100 degree (0..35999, clockwise);
 * @p rotx / @p roty are the rotation pivot in 1/100 key-unit (= key centre when
 * not overridden). Field order == wire order, all u16 LE (16 B total).
 */
struct remappr_keymap_pos {
	uint16_t keycode;
	uint16_t x;
	uint16_t y;
	uint16_t w;
	uint16_t h;
	uint16_t rotation;
	uint16_t rotx;
	uint16_t roty;
};

/**
 * Keymap/layout introspection ops (§5.3). Lets the app fetch the physical board
 * layout (GET_KEY_LAYOUT) to render it; the per-position data is the board's
 * devicetree keymap, not the runtime config blob. Both run on the dispatch
 * thread. @p count returns the total engine positions (== layout entry count);
 * @p get fills @p out for position @p idx and returns 0, or non-zero if @p idx
 * is out of range.
 */
struct remappr_control_keymap_ops {
	uint16_t (*count)(void *user);
	int      (*get)(void *user, uint16_t idx, struct remappr_keymap_pos *out);
	/* Optional (§5.4): layer capacity + defined-layer count + position count
	 * for GET_KEYMAP_BOUNDS. NULL => that verb reports ERR_CMD. */
	void     (*bounds)(void *user, uint8_t *max_layers, uint8_t *active_layers,
			   uint16_t *num_positions);
	/* Optional: one GET_BEHAVIORS page from entry @p start into @p buf
	 * (@p cap bytes). Returns its length, or < 0 when not even one entry
	 * fits. NULL => that verb reports ERR_CMD. */
	int      (*behaviors)(void *user, uint8_t start, uint8_t *buf, size_t cap);
	/* Optional: one GET_TABLE_LIMITS / GET_OP_SUPPORT page from record @p start
	 * into @p buf (@p cap bytes), as behaviors(). NULL => that verb reports
	 * ERR_CMD and is not listed. Encoders: remappr/table_limits.h. */
	int      (*table_limits)(void *user, uint16_t start, uint8_t *buf, size_t cap);
	int      (*op_support)(void *user, uint16_t start, uint8_t *buf, size_t cap);
};

// pattern-check: skip — Strategy extended: mouse_ops mirrors the existing
// layer_ops/keymap_ops wired-handler idiom in this header; consts + one struct.
/* ---- MOUSE namespace (RUCP §5.4, 0x02) ------------------------------------
 * Namespace-scoped opcodes: they share numbers with COMMON verbs and are
 * served ONLY via the 0xE2/UCH router under REMAPPR_NS_MOUSE (never the legacy
 * flat path — dispatch is on the (ns, opcode) pair). Wired via
 * remappr_control_set_mouse_ops(); each verb is manifest-listed only when its
 * op is non-NULL and reports ERR_CMD otherwise. */
enum remappr_mouse_verb {
	/** data: motion-config frame (below). Plaintext-open read. */
	REMAPPR_MOUSE_GET_MOTION_CONFIG = 0x01,
	/** arg: u16 dpi LE (sealed, mutating). ERR_ARG outside min..max. */
	REMAPPR_MOUSE_SET_DPI           = 0x02,
	/** arg: u8 acceleration profile id (sealed, mutating). */
	REMAPPR_MOUSE_SET_ACCEL_PROFILE = 0x03,
	/** arg: u8 scroll mode id (sealed, mutating). */
	REMAPPR_MOUSE_SET_SCROLL_MODE   = 0x04,
	/* 0x05..0x7F reserved (§5.4). */
};

/** GET_MOTION_CONFIG reply: u8 version(=1) | u8 rsvd | u16 dpi_min |
 *  u16 dpi_max | u16 dpi_step | u16 dpi | u8 accel_profile | u8 scroll_mode
 *  (LE). */
#define REMAPPR_CONTROL_MOTION_CONFIG_LEN 12

/** SET_ACCEL_PROFILE ids: the acceleration curve of the active config, or none
 *  (1.0x at every speed). */
#define REMAPPR_MOUSE_ACCEL_FLAT  0U
#define REMAPPR_MOUSE_ACCEL_CURVE 1U

/** SET_SCROLL_MODE ids: the wheel as the sensor reports it, or inverted. */
#define REMAPPR_MOUSE_SCROLL_NORMAL   0U
#define REMAPPR_MOUSE_SCROLL_INVERTED 1U

/** SET_DPI / SET_ACCEL_PROFILE / SET_SCROLL_MODE argument lengths. */
#define REMAPPR_CONTROL_SET_DPI_ARGLEN    2
#define REMAPPR_CONTROL_SET_ACCEL_ARGLEN  1
#define REMAPPR_CONTROL_SET_SCROLL_ARGLEN 1

/** The pointer device's motion configuration (GET_MOTION_CONFIG). @p dpi_min /
 *  @p dpi_max / @p dpi_step describe the sensor's valid range so the app can
 *  render a slider; @p dpi is the current setting. */
struct remappr_control_motion_config {
	uint16_t dpi_min;
	uint16_t dpi_max;
	uint16_t dpi_step;
	uint16_t dpi;
	uint8_t  accel_profile;
	uint8_t  scroll_mode;
};

/**
 * MOUSE-namespace ops (§5.4), wired by a pointer-bearing app. Any member may be
 * NULL — that verb then reports ERR_CMD and is absent from the manifest. Each
 * setter returns 0 on success or non-zero for an out-of-range value
 * (-> ERR_ARG). All run on the dispatch thread.
 */
struct remappr_control_mouse_ops {
	int (*get_motion_config)(void *user,
				 struct remappr_control_motion_config *out);
	int (*set_dpi)(void *user, uint16_t dpi);
	int (*set_accel_profile)(void *user, uint8_t profile);
	int (*set_scroll_mode)(void *user, uint8_t mode);
};

// pattern-check: skip Strategy extended — joystick_ops mirrors the mouse_ops wired-handler idiom above; consts + structs
/* ---- JOYSTICK namespace (0x03, input-layout plan §4) ----------------------
 * Namespace-scoped opcodes, served ONLY via the 0xE2/UCH router under
 * REMAPPR_NS_JOYSTICK. PROVISIONAL: the manifest lists the namespace with
 * ns_version 0 until the layouts below are frozen. Wired via
 * remappr_control_set_joystick_ops(); each verb is manifest-listed only when
 * its op is non-NULL. "axis" in an argument is the ANALOG INPUT index (0..5),
 * not the report axis it maps to. */
enum remappr_joystick_verb {
	/** data: u8 version(=1) | u8 n | n x {i16 raw, i16 value} | u32 buttons |
	 *  u8 hat. raw = the input's ADC count (before the noise filter), value =
	 *  what it puts on its report axis. Plaintext-open read. */
	REMAPPR_JOYSTICK_GET_AXIS_STATE  = 0x01,
	/** arg: u8 axis | u8 out_axis (0..5, 0xFF off) | u8 flags (bit0 invert,
	 *  bit1 radial). Sealed, mutating; live until the next COMMIT, not
	 *  stored. */
	REMAPPR_JOYSTICK_SET_AXIS_MAP    = 0x02,
	/** arg: u8 axis | u8 inner_pct | u8 outer_pct. Sealed, mutating; live
	 *  until the next COMMIT, not stored. */
	REMAPPR_JOYSTICK_SET_DEADZONE    = 0x03,
	/** arg: u8 axis (0xFF = every input) | u8 step (enum
	 *  remappr_joy_calibrate_step). Sealed, mutating. FINISH stores the
	 *  calibration (the unit's, never the config's) and, when the device
	 *  measures them, replies the deadzones its holds suggest: u8 version(=1)
	 *  | u8 n | n x {u8 inner_pct | u8 outer_pct} (0xFF = none measured; a
	 *  radial stick's two inputs carry the stick's). The other steps reply
	 *  nothing. */
	REMAPPR_JOYSTICK_CALIBRATE       = 0x04,
	/** data: u8 version(=1) | u8 hat_ways | u8 n | n x {u8 out_axis | u8 flags
	 *  | u8 curve | u8 inner_pct | u8 outer_pct | i16 min | i16 centre |
	 *  i16 max}, then n x {u8 fuzz | u8 cal_flags} (the noise filter, raw
	 *  counts capped at 255; REMAPPR_JOY_CAL_FLAG_*), which a reader that
	 *  stops after the first n entries never sees. Plaintext-open read. */
	REMAPPR_JOYSTICK_GET_AXIS_CONFIG = 0x05,
	/* 0x06..0x7F reserved. */
};

/** The JOYSTICK namespace's manifest ns_version while provisional. */
#define REMAPPR_JOYSTICK_NS_VERSION 0U

/** Manifest ns_version of the namespaces that have not versioned their wire:
 *  each starts at 1 and is bumped when its layouts change (JOYSTICK, PART and
 *  HOST name theirs beside their verbs). */
#define REMAPPR_COMMON_NS_VERSION   1U
#define REMAPPR_KEYBOARD_NS_VERSION 1U
#define REMAPPR_MOUSE_NS_VERSION    1U
#define REMAPPR_LIGHTING_NS_VERSION 1U
#define REMAPPR_PROFILES_NS_VERSION 1U
#define REMAPPR_INPUT_NS_VERSION    1U

/** CALIBRATE steps. */
enum remappr_joy_calibrate_step {
	REMAPPR_JOY_CAL_BEGIN  = 0, /* start capturing: sweep the stick       */
	REMAPPR_JOY_CAL_CENTRE = 1, /* the stick rests: take it as the centre */
	REMAPPR_JOY_CAL_FINISH = 2, /* end the capture, apply and store it    */
	REMAPPR_JOY_CAL_CANCEL = 3, /* drop the capture                       */
	REMAPPR_JOY_CAL_RESET  = 4, /* back to the board's default, stored    */
	REMAPPR_JOY_CAL_UNDO   = 5, /* back to the calibration before the last
				     * FINISH, RESET or UNDO, stored          */
};

/** GET_AXIS_CONFIG cal_flags: an UNDO would restore an earlier calibration
 *  (kept until the unit restarts). */
#define REMAPPR_JOY_CAL_FLAG_UNDO (1U << 0)

/** CALIBRATE axis byte: every input at once. */
#define REMAPPR_JOY_CAL_ALL_AXES 0xFFU

/** Analog inputs a joystick reply may carry (= the report's axes). */
#define REMAPPR_CONTROL_JOY_AXES_MAX 6U

/** JOYSTICK wire sizes. */
#define REMAPPR_CONTROL_JOY_STATE_HDR_LEN   2U /* version + n            */
#define REMAPPR_CONTROL_JOY_STATE_AXIS_LEN  4U /* i16 raw + i16 value     */
#define REMAPPR_CONTROL_JOY_STATE_TAIL_LEN  5U /* u32 buttons + u8 hat    */
#define REMAPPR_CONTROL_JOY_CONFIG_HDR_LEN  3U /* version + hat_ways + n  */
#define REMAPPR_CONTROL_JOY_CONFIG_AXIS_LEN 11U
#define REMAPPR_CONTROL_JOY_CONFIG_CAL_LEN  2U /* fuzz + cal_flags, after */
#define REMAPPR_CONTROL_SET_AXIS_MAP_ARGLEN 3U
#define REMAPPR_CONTROL_SET_DEADZONE_ARGLEN 3U
#define REMAPPR_CONTROL_CALIBRATE_ARGLEN    2U
#define REMAPPR_CONTROL_JOY_SUGGEST_HDR_LEN  2U /* version + n            */
#define REMAPPR_CONTROL_JOY_SUGGEST_AXIS_LEN 2U /* inner_pct + outer_pct  */

/** One analog input's live state (GET_AXIS_STATE). */
struct remappr_control_joy_axis_state {
	int16_t raw;
	int16_t value;
};

/** The joystick's live state (GET_AXIS_STATE). */
struct remappr_control_joy_state {
	uint8_t  count; /* analog inputs, <= REMAPPR_CONTROL_JOY_AXES_MAX */
	struct remappr_control_joy_axis_state axis[REMAPPR_CONTROL_JOY_AXES_MAX];
	uint32_t buttons;
	uint8_t  hat;
};

/** One analog input's config and calibration (GET_AXIS_CONFIG). */
struct remappr_control_joy_axis_config {
	uint8_t out_axis;
	uint8_t flags;
	uint8_t curve;
	uint8_t inner_pct;
	uint8_t outer_pct;
	int16_t min;
	int16_t centre;
	int16_t max;
	uint16_t fuzz;     /* the noise filter, raw counts */
	uint8_t cal_flags; /* REMAPPR_JOY_CAL_FLAG_*       */
};

/** The deadzones a finished calibration suggests (CALIBRATE FINISH reply),
 *  per input; 0xFF = none measured. */
struct remappr_control_joy_suggest {
	uint8_t count; /* analog inputs, <= REMAPPR_CONTROL_JOY_AXES_MAX */
	uint8_t inner_pct[REMAPPR_CONTROL_JOY_AXES_MAX];
	uint8_t outer_pct[REMAPPR_CONTROL_JOY_AXES_MAX];
};

/** The joystick's config (GET_AXIS_CONFIG). */
struct remappr_control_joy_config {
	uint8_t hat_ways;
	uint8_t count; /* analog inputs, <= REMAPPR_CONTROL_JOY_AXES_MAX */
	struct remappr_control_joy_axis_config axis[REMAPPR_CONTROL_JOY_AXES_MAX];
};

/**
 * JOYSTICK-namespace ops (§4), wired by the joystick app. Any member may be
 * NULL — that verb then reports ERR_CMD and is absent from the manifest. The
 * getters return 0, or non-zero for ERR_STATE. The setters return 0, or
 * non-zero for an input or value out of range (ERR_ARG). calibrate returns 0,
 * -EINVAL for an input or step out of range (ERR_ARG), or another negative
 * value when the step does not fit the capture (finish before a centre, too
 * narrow a sweep, a store failure: ERR_STATE). All run on the dispatch thread.
 */
struct remappr_control_joystick_ops {
	int (*get_axis_state)(void *user, struct remappr_control_joy_state *out);
	int (*set_axis_map)(void *user, uint8_t axis, uint8_t out_axis, uint8_t flags);
	int (*set_deadzone)(void *user, uint8_t axis, uint8_t inner_pct,
			    uint8_t outer_pct);
	int (*calibrate)(void *user, uint8_t axis, uint8_t step);
	int (*get_axis_config)(void *user, struct remappr_control_joy_config *out);
	/* Optional: what the last FINISH measured. NULL = FINISH replies no data. */
	int (*cal_suggest)(void *user, struct remappr_control_joy_suggest *out);
};

// pattern-check: skip Strategy extended — sensor_ops mirrors the joystick_ops wired-handler idiom above; consts + one struct
/* ---- PART namespace (0x0A, was SENSOR; docs/protocols/part-wire-v1.md) -----------------
 * Namespace-scoped opcodes, served ONLY via the 0xE2/UCH router under
 * REMAPPR_NS_SENSOR (the PART namespace keeps the id). FROZEN at ns_version 1:
 * the layouts below; new verbs, registry ids and appended reply bytes only.
 * Wired via remappr_control_set_sensor_ops() (subsys/remappr/part does it);
 * every verb names the part by index and, where it matters, the channel
 * (0 for a single-unit part). Reply bodies are built by lib/parts/settings
 * (<remappr/part.h>, remappr_part_enc_*). Built only with
 * CONFIG_REMAPPR_PART_SETTINGS. */
enum remappr_part_verb {
	/** arg: u8 first (absent = 0). data: remappr_part_enc_sensors(); the host
	 *  re-issues from first + n until it has total. Plaintext-open read. */
	REMAPPR_SENSOR_GET_SENSORS          = 0x01,
	/** arg: u8 part | u8 position | [u8 ch]. data: remappr_part_enc_setting();
	 *  a setting that is not PER_CHANNEL answers for channel 0. Plaintext-open
	 *  read. */
	REMAPPR_SENSOR_GET_SETTING          = 0x02,
	/** arg: u8 part | u8 id | u8 ch | i32 value. data: i32 applied. Sealed,
	 *  mutating; live until the next COMMIT, not stored. */
	REMAPPR_SENSOR_SET_SETTING          = 0x03,
	/** arg: u8 part | u8 position. data: remappr_part_enc_procedure().
	 *  Plaintext-open read. */
	REMAPPR_SENSOR_GET_PROCEDURE        = 0x04,
	/** arg: u8 part | u8 id | u8 step (enum remappr_part_step) | u8 ch
	 *  (REMAPPR_PART_CH_ALL = every channel). data: the status. Sealed,
	 *  mutating. */
	REMAPPR_SENSOR_RUN_PROCEDURE        = 0x05,
	/** arg: u8 part | u8 id | [u8 ch]. data: remappr_part_enc_status().
	 *  Plaintext-open read. */
	REMAPPR_SENSOR_GET_PROCEDURE_STATUS = 0x06,
	/** arg: u8 part | [u8 ch]. data: remappr_part_enc_metrics(). Plaintext-
	 *  open read. */
	REMAPPR_SENSOR_GET_METRICS          = 0x07,
	/** arg: u8 part | [u8 first]. data: remappr_part_enc_io(). Plaintext-open
	 *  read. */
	REMAPPR_SENSOR_GET_IO               = 0x08,
	/** arg: u8 part | u8 id | u8 ch. data: remappr_part_enc_suggestions().
	 *  Plaintext-open read. */
	REMAPPR_SENSOR_GET_PROCEDURE_RESULT = 0x09,
	/* 0x0A..0x7F reserved. */
};

/** The PART namespace's manifest ns_version: frozen. */
#define REMAPPR_SENSOR_NS_VERSION 1U

/** Most parts a device reports. */
#define REMAPPR_CONTROL_SENSORS_MAX 8U
/** Most metrics a part reports (GET_METRICS fits the 48-byte unsealed chunk). */
#define REMAPPR_CONTROL_SENSOR_METRICS_MAX 5U

/** PART argument lengths (the least each verb takes). */
#define REMAPPR_CONTROL_SENSOR_GET_ARGLEN    2U /* part | position or id [| ch]  */
#define REMAPPR_CONTROL_SENSOR_SET_ARGLEN    7U /* part | id | ch | i32 value    */
#define REMAPPR_CONTROL_SENSOR_RUN_ARGLEN    4U /* part | id | step | ch         */
#define REMAPPR_CONTROL_SENSOR_METRIC_ARGLEN 1U /* part [| ch]                   */
#define REMAPPR_CONTROL_SENSOR_IO_ARGLEN     1U /* part [| first]                */
#define REMAPPR_CONTROL_SENSOR_RESULT_ARGLEN 3U /* part | id | ch                */

struct remappr_part_desc;
struct remappr_part_status;
struct remappr_part_suggestion;

/**
 * PART-namespace ops. @ref count and @ref desc are required; any other member
 * may be NULL — that verb then reports ERR_CMD and is absent from the
 * manifest. Each returns 0, -EINVAL / -ENOENT for an unknown part, setting,
 * procedure, channel or a value out of range (ERR_ARG), or another negative
 * value when the request does not fit the part's state: not ready, a gated
 * option before its procedure, a step out of order (ERR_STATE). All run on
 * the dispatch thread.
 */
struct remappr_control_sensor_ops {
	uint8_t (*count)(void *user);
	const struct remappr_part_desc *(*desc)(void *user, uint8_t part);
	int (*get)(void *user, uint8_t part, uint8_t ch, uint8_t id, int32_t *value,
		   int32_t *dflt);
	int (*set)(void *user, uint8_t part, uint8_t ch, uint8_t id, int32_t value,
		   int32_t *applied);
	int (*run)(void *user, uint8_t part, uint8_t ch, uint8_t proc, uint8_t step,
		   struct remappr_part_status *st);
	int (*status)(void *user, uint8_t part, uint8_t ch, uint8_t proc,
		      struct remappr_part_status *st);
	int (*metrics)(void *user, uint8_t part, uint8_t ch, int32_t *values);
	/** @return suggestions written into @p out (up to @p max), or a negative
	 *  errno. */
	int (*suggest)(void *user, uint8_t part, uint8_t ch, uint8_t proc,
		       struct remappr_part_suggestion *out, uint8_t max);
};

/* ---- INPUT namespace (0x09, input-layout plan §2) -------------------------
 * Namespace-scoped opcodes, served ONLY via the 0xE2/UCH router under
 * REMAPPR_NS_INPUT. Wired via remappr_control_set_input_ops(); the namespace is
 * absent from the manifest/personality map until then. */
enum remappr_input_verb {
	/** arg: u16 start (absent = 0). data: u8 version | u8 form | u16 total |
	 *  u16 start | u8 count | count x 20-B entry (<remappr/input_layout.h>).
	 *  Plaintext-open read, paged like GET_KEY_LAYOUT: the host re-issues with
	 *  start += count until start >= total. */
	REMAPPR_INPUT_GET_INPUT_LAYOUT = 0x01,
	/* 0x02..0x7F reserved. */
};

/* GET_RATE_LIMITS reply (§7.4): u8 version(=1) | u8 supported_mask | u16
 * usb_cap_hz | u16 radio_cap_hz | u16 current_hz (LE). supported_mask indexes
 * remappr_report_rate_steps[]; a cap of 0 means that transport leg is absent. */
#define REMAPPR_CONTROL_RATE_LIMITS_LEN 8

/* SET_REPORT_RATE argument: u16 desired_hz (LE). Reply: u16 applied_hz — the
 * rate the core clamped to (min(usb, radio), snapped down to a supported step). */
#define REMAPPR_CONTROL_SET_RATE_ARGLEN 2

// pattern-check: skip Strategy extended — rate_ops mirrors the mouse_ops/layer_ops wired-handler idiom above
/**
 * COMMON-namespace report-rate ops (§7.4), wired by a host-facing node via
 * remappr_control_set_rate_ops(). Either member NULL => GET_RATE_LIMITS /
 * SET_REPORT_RATE report ERR_CMD and are absent from the manifest. The control
 * core owns the clamp policy (remappr_report_rate_clamp / _supported_mask, see
 * <remappr/report_rate.h>); the glue only reports the transport ceilings and
 * applies an already-validated rate. All run on the dispatch thread.
 */
struct remappr_control_rate_ops {
	/* Report the USB + 2.4GHz radio rate ceilings (Hz) and the currently
	 * applied rate. A cap of 0 means that transport leg is absent (a wired
	 * keyboard reports radio_cap=0; a dongle-only node reports usb_cap=0). */
	void (*get_caps)(void *user, uint16_t *usb_cap_hz,
			 uint16_t *radio_cap_hz, uint16_t *current_hz);
	/* Apply @p applied_hz — already clamped by the core to a supported step
	 * within the caps. May re-enumerate USB / retune the radio TDMA leg.
	 * @return 0 on success; non-zero maps to ERR_STATE. */
	int (*apply_rate)(void *user, uint16_t applied_hz);
};

/**
 * Forget the bonded dongle and re-arm for a fresh pair (UNPAIR_RADIO, P1 node
 * re-pair — see docs/design/node-repair-design.md). The glue calls the radio core
 * (remappr_radio_unpair), which drops the bond in RAM and at rest and, on a
 * split tier, relays the unpair to the radio coprocessor over SPI. Runs on the
 * dispatch thread. @return 0 on success; non-zero (e.g. the link queue is full)
 * maps to REMAPPR_CTRL_ERR_STATE.
 */
typedef int (*remappr_control_unpair_fn)(void *user);

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/**
 * Fill @p out with a fresh diagnostics snapshot for GET_DIAGNOSTICS (§20). The
 * glue reads the live values (reset cause, role/personality, enabled modules,
 * resource headroom, stack high-water) — see subsys/remappr/diagnostics. Runs on
 * the dispatch thread. @return 0 on success; non-zero maps to ERR_STATE.
 */
typedef int (*remappr_control_diag_fn)(void *user,
				       struct remappr_diagnostics *out);
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* Forward declaration: the auth session FSM + keys live in lib/control_auth; the
 * control core only holds a pointer to one (wired via remappr_control_set_auth).
 * The full type is pulled in by control.c, not by every control.h includer. */
struct remappr_control_auth;
#endif

/* The setter of a verb family that is built out (CONFIG_REMAPPR_CONTROL_NS_*
 * off): an inline no-op, so the wiring call needs no guard of its own and the
 * handler it would wire is dropped with it (universal device model invariant 1). */
#define REMAPPR_CONTROL_SETTER_STUB(name, type)                                \
	static inline void name(struct remappr_control *c, type fn, void *user) \
	{                                                                       \
		(void)c;                                                        \
		(void)fn;                                                       \
		(void)user;                                                     \
	}

struct remappr_control {
	struct remappr_device_info  info;
	struct remappr_config_store *store;
	remappr_control_activate_fn  activate;
	void                        *activate_user;
	/* Identity flags only the image knows (1 << REMAPPR_WIRE_IDF_*), set with
	 * remappr_control_set_identity_flags(); the core adds its own. */
	uint32_t                     identity_flags;
	/* The request being dispatched comes from a transport other than the one
	 * holding the live control session (GET_IDENTITY's link-busy flag). Set by
	 * the dispatch glue on its own thread before each dispatch. */
	bool                         link_busy;

	/* Optional BLE profile-slot manager (§13). NULL until wired via
	 * remappr_control_set_profiles(); profile commands then report ERR_CMD. */
	struct remappr_profile_mgr        *profiles;
	remappr_control_profile_action_fn  profile_action;
	void                              *profile_action_user;
	remappr_control_profile_cmd_fn     profile_cmd; /* NULL: run on the manager */

#ifdef CONFIG_REMAPPR_CONTROL_NS_RGB
	/* Optional RGB handler (§7/§18). NULL until wired via
	 * remappr_control_set_rgb_handler(); SET_RGB then reports ERR_CMD. */
	remappr_control_rgb_fn  rgb;
	void                   *rgb_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_HAPTIC
	/* Optional haptic handler (§7/§18). NULL until wired via
	 * remappr_control_set_haptic_handler(); HAPTIC_PULSE then reports ERR_CMD. */
	remappr_control_haptic_fn  haptic;
	void                      *haptic_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_DISPLAY
	/* Optional display handler (§7/§18). NULL until wired via
	 * remappr_control_set_display_handler(); SET_DISPLAY then reports ERR_CMD. */
	remappr_control_display_fn  display;
	void                       *display_user;
#endif

	/* Optional error-counter source (§20). NULL until wired via
	 * remappr_control_set_err_counters_source(); GET_ERROR_COUNTERS then
	 * reports ERR_CMD. */
	remappr_control_err_counters_fn  err_counters;
	void                            *err_counters_user;

#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG
	/* Optional cluster-diagnostics source (§N4b-3). NULL until wired via
	 * remappr_control_set_cluster_diag_source(); GET_CLUSTER_DIAG then reports
	 * ERR_CMD. */
	remappr_control_cluster_diag_fn  cluster_diag;
	void                            *cluster_diag_user;
#endif

	/* RUCP §7.5 event subscription (§N4b-3): bitmask of subscribed event classes
	 * (enum remappr_control_event_class), 0 = none. SUBSCRIBE_EVENTS/UNSUBSCRIBE
	 * set/clear it; remappr_control_encode_event gates on it. Global to the context
	 * (one host session at a time). event_seq stamps emitted event frames. */
	uint32_t event_subs;
	uint8_t  event_seq;

	/* GET_LIMITS feature bits only the image knows it honors (e.g. the mouse's
	 * TBL_MOUSE v3), added by remappr_control_add_features(); the rest are
	 * derived from what is wired and built (audit 2026-11 E #31). */
	uint32_t features_extra;

#ifdef CONFIG_REMAPPR_CONTROL_NS_LAYER
	/* Optional runtime layer ops (§28). NULL until wired via
	 * remappr_control_set_layer_ops(); the layer verbs then report ERR_CMD. */
	const struct remappr_control_layer_ops *layer_ops;
	void                                   *layer_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_KEYMAP
	/* Optional keymap/layout ops (§5.3). NULL until wired via
	 * remappr_control_set_keymap_ops(); GET_KEY_LAYOUT then reports ERR_CMD. */
	const struct remappr_control_keymap_ops *keymap_ops;
	void                                    *keymap_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_UNICODE
	/* Optional unicode input-method ops (§5.2-E). NULL until wired via
	 * remappr_control_set_unicode_ops(); GET/SET_UNICODE_MODE then report
	 * ERR_CMD and the verbs are absent from the manifest. */
	const struct remappr_control_unicode_ops *unicode_ops;
	void                                     *unicode_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_MOUSE
	/* Optional MOUSE-namespace ops (§5.4). NULL until wired via
	 * remappr_control_set_mouse_ops(); the MOUSE verbs then report ERR_CMD
	 * and the namespace is absent from the manifest/personality map. */
	const struct remappr_control_mouse_ops *mouse_ops;
	void                                   *mouse_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_JOYSTICK
	/* Optional JOYSTICK-namespace ops (input-layout plan §4). NULL until
	 * wired via remappr_control_set_joystick_ops(); the JOYSTICK verbs then
	 * report ERR_CMD and the namespace is absent from the manifest. */
	const struct remappr_control_joystick_ops *joystick_ops;
	void                                      *joystick_user;
#endif

#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
	/* Optional INPUT-namespace layout source (input-layout plan §2). NULL
	 * until wired via remappr_control_set_input_ops(); GET_INPUT_LAYOUT then
	 * reports ERR_CMD and the namespace is absent from the manifest. */
	const struct remappr_input_layout_ops *input_ops;
	void                                  *input_user;
#endif

#ifdef CONFIG_REMAPPR_HOST_VALUES
	/* Optional HOST-namespace ops (display part design §4). NULL until wired
	 * via remappr_control_set_host_ops(); the HOST verbs then report ERR_CMD
	 * and the namespace is absent from the manifest. */
	const struct remappr_control_host_ops *host_ops;
	void                                  *host_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	/* Optional CLUSTER-namespace ops (§7.1). NULL until the cluster service
	 * wires them; the namespace is then absent and its verbs report ERR_CMD. */
	const struct remappr_control_cluster_ops *cluster_ops;
	void                                     *cluster_user;
#endif

#ifdef CONFIG_REMAPPR_PART_SETTINGS
	/* Optional SENSOR-namespace ops (sensor-settings plan §3). NULL until
	 * wired via remappr_control_set_sensor_ops(); the SENSOR verbs then
	 * report ERR_CMD and the namespace is absent from the manifest. */
	const struct remappr_control_sensor_ops *sensor_ops;
	void                                    *sensor_user;
#endif

	/* Optional COMMON report-rate ops (§7.4). NULL until wired via
	 * remappr_control_set_rate_ops(); GET_RATE_LIMITS / SET_REPORT_RATE then
	 * report ERR_CMD and are absent from the manifest. */
	const struct remappr_control_rate_ops *rate_ops;
	void                                  *rate_user;

#ifdef CONFIG_REMAPPR_CONTROL_NS_UNPAIR
	/* Optional radio-unpair hook (P1 node re-pair). NULL until wired via
	 * remappr_control_set_unpair(); UNPAIR_RADIO then reports ERR_CMD. */
	remappr_control_unpair_fn  unpair;
	void                      *unpair_user;
#endif

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	/* Optional diagnostics source (§20). NULL until wired via
	 * remappr_control_set_diag_source(); GET_DIAGNOSTICS then reports ERR_CMD. */
	remappr_control_diag_fn  diag;
	void                    *diag_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* Optional control-plane auth session (§19, Phase I). NULL until wired via
	 * remappr_control_set_auth(); when wired, mutating verbs are served only
	 * through remappr_control_dispatch_sealed() (a possession-proven envelope)
	 * and a plaintext mutating verb reports ERR_AUTH. Reads stay open. */
	struct remappr_control_auth *auth;

	/* Optional FINISH bond policy (§19). NULL => first-contact TOFU (the pre-
	 * glue behavior); when wired the core pins the session to the bonded host
	 * identity. See struct remappr_control_auth_hooks. */
	const struct remappr_control_auth_hooks *auth_hooks;
#endif
};

void remappr_control_init(struct remappr_control *c,
			  const struct remappr_device_info *info,
			  struct remappr_config_store *store,
			  remappr_control_activate_fn activate,
			  void *activate_user);

/**
 * Wire a BLE profile-slot manager (§13) into the control core, enabling the
 * GET_PROFILE_STATUS / SELECT_PROFILE / CLEAR_PROFILE commands. @p action (may
 * be NULL) receives the action bitmask each select/clear emits so the glue can
 * drive the radio. Pass @p profiles = NULL to disable the commands again.
 */
void remappr_control_set_profiles(struct remappr_control *c,
				  struct remappr_profile_mgr *profiles,
				  remappr_control_profile_action_fn action,
				  void *action_user);

/**
 * Route SELECT_PROFILE / CLEAR_PROFILE through @p cmd instead of calling the
 * manager directly. The BLE glue's manager races the BT RX callbacks and is
 * guarded by its own lock, which only its own entry points take. NULL restores
 * the direct call.
 */
void remappr_control_set_profile_cmd(struct remappr_control *c,
				     remappr_control_profile_cmd_fn cmd);

/**
 * Wire an RGB handler (§7/§18) into the control core, enabling the SET_RGB
 * command. @p fn receives the decoded effect state to apply. Pass @p fn = NULL
 * to disable the command again (SET_RGB then reports ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_RGB
void remappr_control_set_rgb_handler(struct remappr_control *c,
				     remappr_control_rgb_fn fn, void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_rgb_handler, remappr_control_rgb_fn)
#endif

/**
 * Wire a haptic handler (§7/§18) into the control core, enabling the
 * HAPTIC_PULSE command and the HAPTIC capability bit. @p fn receives the
 * decoded trigger to fire cluster-wide. Pass @p fn = NULL to disable the
 * command again (HAPTIC_PULSE then reports ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_HAPTIC
void remappr_control_set_haptic_handler(struct remappr_control *c,
					remappr_control_haptic_fn fn,
					void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_haptic_handler, remappr_control_haptic_fn)
#endif

/**
 * Wire a display handler (§7/§18) into the control core, enabling the
 * SET_DISPLAY command and the DISPLAY capability bit. @p fn receives the raw
 * DISPLAY_DATA body to decode + push cluster-wide. Pass @p fn = NULL to
 * disable the command again (SET_DISPLAY then reports ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_DISPLAY
void remappr_control_set_display_handler(struct remappr_control *c,
					 remappr_control_display_fn fn,
					 void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_display_handler, remappr_control_display_fn)
#endif

/**
 * Wire an error-counter source (§20) into the control core, enabling the
 * GET_ERROR_COUNTERS verb and the ERR_COUNTERS capability bit. Pass @p fn =
 * NULL to disable the verb again (it then reports ERR_CMD).
 */
void remappr_control_set_err_counters_source(struct remappr_control *c,
					     remappr_control_err_counters_fn fn,
					     void *user);

/**
 * Wire a cluster-diagnostics source (§N4b-3) into the control core, enabling the
 * GET_CLUSTER_DIAG verb and the CLUSTER_DIAG capability bit. Pass @p fn = NULL to
 * disable the verb again (it then reports ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG
void remappr_control_set_cluster_diag_source(struct remappr_control *c,
					     remappr_control_cluster_diag_fn fn,
					     void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_cluster_diag_source, remappr_control_cluster_diag_fn)
#endif

/**
 * Build an unsolicited RUCP event frame — [0xE2][UCH flags=EVENT][event_id | seq |
 * u16 len | payload] — for @p event_id/@p payload into @p out, but ONLY if a host
 * has subscribed to @p event_class via SUBSCRIBE_EVENTS. @return the framed length,
 * or 0 when no subscriber / the arguments do not fit (the caller then emits
 * nothing). Transport-agnostic: the app glue pushes the returned bytes on each
 * connected transport's lossy event endpoint. @p ns is the UCH namespace.
 */
size_t remappr_control_encode_event(struct remappr_control *c, uint8_t ns,
				    uint32_t event_class, uint8_t event_id,
				    const uint8_t *payload, size_t plen,
				    uint8_t *out, size_t cap);

/**
 * Wire runtime layer ops (§28) into the control core, enabling the
 * SET_BASE_LAYER / GET_LAYER_STATE commands and the LAYERS capability bit.
 * @p ops must outlive the control core. Pass @p ops = NULL to disable the
 * commands again (they then report ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_LAYER
void remappr_control_set_layer_ops(struct remappr_control *c,
				   const struct remappr_control_layer_ops *ops,
				   void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_layer_ops, const struct remappr_control_layer_ops *)
#endif

/**
 * Wire keymap/layout ops (§5.3) into the control core, enabling the
 * GET_KEY_LAYOUT verb and the KEYMAP capability bit. @p ops must outlive the
 * control core. Pass @p ops = NULL to disable the verb again (it then reports
 * ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_KEYMAP
void remappr_control_set_keymap_ops(struct remappr_control *c,
				    const struct remappr_control_keymap_ops *ops,
				    void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_keymap_ops, const struct remappr_control_keymap_ops *)
#endif

/**
 * Wire the unicode input-method ops (§5.2-E) into the control core, enabling
 * GET/SET_UNICODE_MODE and the UNICODE capability bit. @p ops must outlive the
 * control core. Pass @p ops = NULL to disable the verbs again.
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_UNICODE
void remappr_control_set_unicode_ops(struct remappr_control *c,
				     const struct remappr_control_unicode_ops *ops,
				     void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_unicode_ops, const struct remappr_control_unicode_ops *)
#endif

/**
 * Wire the MOUSE-namespace ops (§5.4) into the control core: the wired verbs
 * appear in the manifest, the MOUSE namespace joins the personality map and
 * the CAP_MOUSE capability bit is set. Pass @p ops = NULL to disable again.
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_MOUSE
void remappr_control_set_mouse_ops(struct remappr_control *c,
				   const struct remappr_control_mouse_ops *ops,
				   void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_mouse_ops, const struct remappr_control_mouse_ops *)
#endif

/**
 * Wire the JOYSTICK-namespace ops (input-layout plan §4) into the control
 * core: the wired verbs appear in the manifest (ns_version 0, provisional),
 * the JOYSTICK namespace joins the personality map and the CAP_JOYSTICK bit is
 * set. Pass @p ops = NULL to disable again.
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_JOYSTICK
void remappr_control_set_joystick_ops(struct remappr_control *c,
				      const struct remappr_control_joystick_ops *ops,
				      void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_joystick_ops, const struct remappr_control_joystick_ops *)
#endif

/**
 * Wire the COMMON report-rate ops (§7.4) into the control core, enabling the
 * GET_RATE_LIMITS / SET_REPORT_RATE verbs. @p ops reports the transport rate
 * ceilings + current rate and applies a core-clamped rate. Pass @p ops = NULL to
 * disable the verbs again (they then report ERR_CMD). Built only when
 * CONFIG_REMAPPR_REPORT_RATE is set.
 */
void remappr_control_set_rate_ops(struct remappr_control *c,
				  const struct remappr_control_rate_ops *ops,
				  void *user);

/**
 * Wire the SENSOR-namespace ops (sensor-settings plan §3) into the control
 * core: the wired verbs appear in the manifest (ns_version 0, provisional),
 * SENSOR joins the personality map and the CAP_SENSOR bit is set. @p ops must
 * outlive the control core. Pass @p ops = NULL to disable again. Built only
 * when CONFIG_REMAPPR_PART_SETTINGS is set.
 */
// pattern-check: skip Strategy extended — host_ops mirrors sensor_ops; one struct + one setter
/** HOST-namespace ops (display part design §4; verbs and layouts in
 *  lib/host_values/include/remappr/host_values.h). */
struct remappr_control_host_ops {
	/** The keys the stored screens show, up to @p cap into @p out.
	 *  @return how many. */
	int (*keys)(void *user, uint8_t *out, uint8_t cap);
	/** One SET_HOST_VALUE. @return >= 0, or -EINVAL / -ENOSPC. */
	int (*set)(void *user, uint8_t key, uint8_t type, uint8_t off, uint8_t total,
		   const uint8_t *data, size_t len);
	/** CLEAR_HOST_VALUES. */
	void (*clear)(void *user);
};

/** Wire the HOST namespace (subsys/remappr/host_values does it). */
void remappr_control_set_host_ops(struct remappr_control *c,
				  const struct remappr_control_host_ops *ops, void *user);

void remappr_control_set_sensor_ops(struct remappr_control *c,
				    const struct remappr_control_sensor_ops *ops,
				    void *user);

/**
 * Wire the INPUT-namespace layout source (input-layout plan §2) into the
 * control core: GET_INPUT_LAYOUT answers from @p ops and INPUT joins the
 * manifest and the personality map. @p ops must outlive the control core.
 * Pass @p ops = NULL to disable again. Built only when
 * CONFIG_REMAPPR_INPUT_LAYOUT is set.
 */
void remappr_control_set_input_ops(struct remappr_control *c,
				   const struct remappr_input_layout_ops *ops,
				   void *user);

/**
 * Wire a radio-unpair hook (P1 node re-pair) into the control core, enabling the
 * owner-sealed UNPAIR_RADIO verb and the PAIRING capability bit. @p fn forgets
 * the bonded dongle and re-arms for a fresh pair. Pass @p fn = NULL to disable
 * the verb again (it then reports ERR_CMD).
 */
#ifdef CONFIG_REMAPPR_CONTROL_NS_UNPAIR
void remappr_control_set_unpair(struct remappr_control *c,
				remappr_control_unpair_fn fn, void *user);
#else
REMAPPR_CONTROL_SETTER_STUB(remappr_control_set_unpair, remappr_control_unpair_fn)
#endif

/**
 * Add GET_LIMITS feature bits (REMAPPR_FEAT_*) this image honors that the
 * control core cannot see from its wiring or build, such as the mouse applying
 * TBL_MOUSE v3 DPI stages. Bits accumulate; call after remappr_control_init().
 */
void remappr_control_add_features(struct remappr_control *c, uint32_t bits);

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/**
 * Wire a diagnostics source (§20) into the control core, enabling the
 * GET_DIAGNOSTICS command and the DIAGNOSTICS capability bit. @p fn fills a
 * fresh snapshot per request. Pass @p fn = NULL to disable the command again
 * (GET_DIAGNOSTICS then reports ERR_CMD).
 */
void remappr_control_set_diag_source(struct remappr_control *c,
				     remappr_control_diag_fn fn, void *user);
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/**
 * Wire a control-plane auth session (§19) into the control core: enables the
 * CONTROL_AUTH_BEGIN/FINISH handshake verbs and the AUTH capability bit, and
 * gates the mutating verbs — once wired they are accepted only through
 * remappr_control_dispatch_sealed(). @p auth must outlive the control core (it
 * holds the handshake FSM and session keys). Pass @p auth = NULL to disable.
 */
void remappr_control_set_auth(struct remappr_control *c,
			      struct remappr_control_auth *auth);

/* FINISH bond-policy verdict the hook returns per handshake. */
enum remappr_control_bond_verdict {
	REMAPPR_CONTROL_BOND_TOFU = 0, /* allow a first-contact/added bind (out unused)  */
	REMAPPR_CONTROL_BOND_ENFORCE,  /* require the presented key to equal @p out      */
	REMAPPR_CONTROL_BOND_DENY,     /* refuse the handshake (unknown host, bad store) */
};

/**
 * FINISH bond policy (§19). The pure core derives the session against whatever
 * host key FINISH carries, so a bonded device MUST pin that key to the trusted
 * identity — otherwise any host could establish a working session and seal
 * mutating verbs. The pin (the stored bond) and its presence-gated override live
 * in NVS/uptime glue, not the core, so the core defers to these hooks. With no
 * hooks wired the handshake is first-contact TOFU.
 */
struct remappr_control_auth_hooks {
	/* Per-FINISH verdict for the host key the handshake presented (32 B):
	 * ENFORCE (fill @p out, 32 B, with the trusted key the presented key must
	 * match — for a multi-bond trust set that is @p presented itself when it is
	 * a member), TOFU (allow a bind: no bond stored, or a presence-authorized
	 * addition), or DENY (refuse: an unknown host outside a presence window, or
	 * an unreadable bond store — fail closed, never accept-any-host). */
	enum remappr_control_bond_verdict (*bond_policy)(void *ctx,
							  const uint8_t presented[32],
							  uint8_t out[32]);
	/* Called only after a TOFU FINISH establishes a session: persist @p peer
	 * (32 B) as the new bond. The glue must also spend the presence window here
	 * regardless of whether persistence succeeds (one rebind per window). */
	void (*on_bound)(void *ctx, const uint8_t peer[32]);
	void *ctx;
};

/**
 * Wire the FINISH bond policy above into the control core. @p hooks must outlive
 * the core. Pass NULL to revert to first-contact TOFU. Needs an auth session
 * (remappr_control_set_auth) to have any effect.
 */
void remappr_control_set_auth_hooks(struct remappr_control *c,
				    const struct remappr_control_auth_hooks *hooks);

/**
 * Plaintext dispatch entry for an auth-aware transport: identical to
 * remappr_control_dispatch() for reads and the handshake verbs, but a mutating
 * (or unknown) verb is refused with REMAPPR_CTRL_ERR_AUTH — it must instead
 * arrive sealed via remappr_control_dispatch_sealed(). With no session wired
 * (@p c->auth == NULL) it is a transparent pass-through, so a transport may call
 * it unconditionally. (The gate lives here, not in remappr_control_dispatch(),
 * so the base router stays byte-for-byte identical on no-auth builds.)
 *
 * @return response length, same contract as remappr_control_dispatch().
 */
size_t remappr_control_dispatch_gated(struct remappr_control *c,
				      const uint8_t *req, size_t req_len,
				      uint8_t *resp, size_t resp_cap);

/**
 * Dispatch one sealed request envelope (counter | ciphertext | tag) from a host
 * that holds a session: open it (proving possession of the bonded identity and
 * rejecting replays), route the inner verb WITHOUT the plaintext mutating-verb
 * gate, and seal the response back into @p resp. On any open failure (tamper,
 * replay, no session) it replies with a short plaintext ERR_AUTH status frame.
 *
 * @return sealed response length, or 0 if auth is not wired or @p resp_cap is
 *         too small for the reply.
 */
size_t remappr_control_dispatch_sealed(struct remappr_control *c,
				       const uint8_t *env, size_t env_len,
				       uint8_t *resp, size_t resp_cap);
#endif

/* ---- dispatch entry points — return-value convention --------------------- *
 * Every remappr_control_dispatch*() below returns a size_t: the number of bytes
 * written into @p resp that the transport must emit. 0 is NOT an error code —
 * it means "emit nothing" (the request was too short to parse, @p resp_cap is
 * too small for even a header, or it was a fire-and-forget universal request).
 * A genuine protocol failure is still a non-zero reply: the response frame
 * carries an enum remappr_control_status (ERR_CMD/ARG/AUTH/...) in its header.
 *
 * This "bytes-to-send, 0 = no reply" contract is deliberately distinct from the
 * negative-errno style of the wire codecs (enum remappr_node_proto_err in
 * node_proto.h, enum remappr_config_result in config_blob.h, both <0 = fail):
 * a dispatcher's return value IS the transport payload length, not a pass/fail
 * verdict, so 0 is the natural "say nothing" sentinel rather than success.
 */

/**
 * Dispatch one request frame and build one response frame into @p resp.
 *
 * @return response length (>= REMAPPR_CONTROL_RESP_HDR_LEN), or 0 if the
 *         request is too short to parse or @p resp_cap is too small for a
 *         header (nothing can be replied).
 */
size_t remappr_control_dispatch(struct remappr_control *c, const uint8_t *req,
				size_t req_len, uint8_t *resp, size_t resp_cap);

/**
 * Dispatch one universal (RUCP) frame. @p req includes the 0xE2 tag at req[0]:
 *   plaintext     : [0xE2][UCH:8][inner request]
 *   sealed, direct : [0xE2][0xE1][ctr:4]AEAD(UCH:8 || inner request)[tag:16]
 * Peels the UCH, enforces the Phase-1 direct-attach invariant (target_node == 0,
 * reserved == 0, no request flags), routes the inner verb under its namespace
 * through the EXISTING dispatch core (plaintext reads gated; sealed verbs
 * ungated/authorized), and wraps the response back as a universal frame
 * ([0xE2][UCH RESP][inner response], sealed symmetrically). The new COMMON
 * discovery verbs (0x04-0x09, 0x16, 0x17) are served only here, never on the
 * legacy flat path. A transport demuxes byte 0 and calls this on a 0xE2 frame.
 *
 * @return universal response length, or 0 for no reply (fire-and-forget
 *         request_id == 0xFF, a frame too short to parse, or resp_cap too small).
 */
size_t remappr_control_dispatch_universal(struct remappr_control *c,
					  const uint8_t *req, size_t req_len,
					  uint8_t *resp, size_t resp_cap);

/**
 * As remappr_control_dispatch_universal(), but for a frame that arrived over the
 * authenticated RELAY leg (app -> dongle -> node, RUCP §6): the dongle routed it
 * here on this node's short-id, so a plaintext outer-UCH target_node != 0 is
 * authenticated by the relay leg and accepted. Every other invariant (reserved,
 * flags, the sealed AEAD path) is identical. Callers MUST invoke this ONLY for
 * frames that genuinely arrived off the relay leg (the radio control owner),
 * never for a direct USB/BLE frame — it replaces the app-side outer-target
 * rewrite (N2b) and shifts the target's trust onto the relay session.
 */
size_t remappr_control_dispatch_universal_relayed(struct remappr_control *c,
						  const uint8_t *req,
						  size_t req_len, uint8_t *resp,
						  size_t resp_cap);

/**
 * Universal dispatch for a frame that reached this node over the CLUSTER relay
 * (docs/plans/universal-device-model.md §7.3, REMAPPR_PKT_RUCP_RELAY). As the relayed
 * entry, and plaintext mutating verbs answer ERR_AUTH whatever the auth setting
 * (ruling Q13): a member reads in plaintext and changes only sealed.
 */
size_t remappr_control_dispatch_universal_cluster(struct remappr_control *c,
						  const uint8_t *req, size_t req_len,
						  uint8_t *resp, size_t resp_cap);

/**
 * True iff @p req carries a §19 auth handshake (AUTH_BEGIN/FINISH), in EITHER
 * framing the cross-transport owner guard must gate before dispatch:
 *   legacy/direct : req[0] == 0x60 / 0x61
 *   universal/relay: [0xE2][UCH ver=2 ...8...][inner 0x60 / 0x61]   (plaintext)
 *
 * The sealed universal forms ([0xE2][0xE1]… and [0xE2][UCH][0xE1]…) are NOT
 * handshakes — a handshake establishes the seal and can never be sealed. Pure
 * (no state, no crypto) so the transport glue's "is this a handshake?" decision
 * is unit-testable on native_sim. @p req may be NULL only when @p n == 0.
 */
bool remappr_ctrl_frame_is_handshake(const uint8_t *req, size_t n);

#ifdef CONFIG_REMAPPR_IDENTITY
/**
 * Encode this device's identity block (personality, flags, hw_caps, UID,
 * cluster, firmware and config versions; remappr/identity.h) into @p out — what
 * a host reads to recognise the device without a VID/PID. Served as the USB
 * control interface's Feature report and as GET_IDENTITY.
 *
 * The core sets the flags it knows (auth required, factory config, coordinator,
 * relays, dev USB IDs) plus those set with remappr_control_set_identity_flags().
 * @p link_busy sets the link-busy flag: another transport than the reader's
 * holds the single live control session.
 *
 * Config-locked and bootloader stay 0: firmware has no config lock, and a
 * device in its bootloader does not run this image.
 *
 * @return the block length, or a negative errno from remappr_identity_encode().
 */
int remappr_control_identity(struct remappr_control *c, uint8_t *out, size_t cap,
			     bool link_busy);

/** Identity flags only the image knows, e.g. safe mode (1 << REMAPPR_WIRE_IDF_*). */
void remappr_control_set_identity_flags(struct remappr_control *c, uint32_t flags);
#endif

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_H_ */
