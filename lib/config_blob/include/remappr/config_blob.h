/*
 * Remappr binary config blob — TLV container codec, validator and keymap
 * decoder. Pure C, no Zephyr dependency, so it is the firmware-side "final
 * gate" (§21) that is unit-tested AND fuzzed on native_sim (§35).
 *
 * The app-side TypeScript compiler (§21) produces these blobs from JSON; the
 * firmware NEVER parses JSON. A blob is a small header followed by a sequence
 * of length-prefixed tables (§19):
 *
 *   header                              (REMAPPR_BLOB_HEADER_LEN bytes)
 *   table { u16 id | u16 version | u32 len | bytes }   (repeated)
 *
 * Forward compatibility (§19): readers SKIP unknown table_ids; the header
 * carries min_reader_version so older firmware refuses blobs it cannot honor;
 * within a table version fields are append-only; firmware never migrates (the
 * compiler owns all migration).
 *
 * All multi-byte integers are little-endian.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONFIG_BLOB_H_
#define REMAPPR_CONFIG_BLOB_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/behavior_table.h>
#include <remappr/rgb.h>
#include <remappr/role.h>
#include <remappr/action.h>
#include <remappr/radio_settings.h>
#include <remappr/mouse.h> /* accel point, motion flags, button-map size */
#include <remappr/joystick.h> /* axis config, curves, input count */
#include <remappr/part.h> /* TBL_SENSOR entries */

#ifdef __cplusplus
extern "C" {
#endif

/** Blob magic: "RMBC" (Remappr Binary Config), little-endian u32. */
#define REMAPPR_BLOB_MAGIC 0x43424D52U

/** Container format this firmware understands. A blob whose
 *  header.min_reader_version exceeds this is refused. */
#define REMAPPR_BLOB_READER_VERSION 1U

#define REMAPPR_BLOB_HEADER_LEN 20U
#define REMAPPR_BLOB_TABLE_HDR_LEN 8U

/** Table identifiers (§19). Unknown ids are skipped by readers. */
enum remappr_table_id {
	REMAPPR_TBL_LAYER    = 1,
	REMAPPR_TBL_LAYOUT   = 2,
	REMAPPR_TBL_BINDING  = 3,
	REMAPPR_TBL_BEHAVIOR = 4,
	REMAPPR_TBL_COMBO    = 5,
	REMAPPR_TBL_MACRO    = 6, /* macro step lists; a CALL step plays another (§43.5) */
	REMAPPR_TBL_RGB      = 7,
	REMAPPR_TBL_MOUSE    = 8,
	REMAPPR_TBL_PROFILE  = 9,
	REMAPPR_TBL_ALIAS    = 10,
	REMAPPR_TBL_SECURITY = 11,
	REMAPPR_TBL_SUBS     = 12, /* sub-behaviors for composite cells (§43.3) */
	REMAPPR_TBL_CONDITIONAL = 13, /* conditional (tri-)layers (§44.3) */
	REMAPPR_TBL_KEY_OVERRIDE = 14, /* key overrides (§43.5) */
	REMAPPR_TBL_LEADER   = 15, /* leader sequences (§43.5) */
	REMAPPR_TBL_PERSONALITY = 16, /* declared device personality (§29, Phase D) */
	REMAPPR_TBL_ACTION_BINDING = 17, /* semantic action bindings (§F, Phase F) */
	REMAPPR_TBL_POSHOLD = 18, /* positional hold-trigger lists (§28; per behavior) */
	REMAPPR_TBL_NAMES   = 19, /* display names for macros + composites (§24) */
	REMAPPR_TBL_ENCODER = 20, /* rotary-encoder detent/press bindings (§4a) */
	REMAPPR_TBL_CLUSTER = 21, /* mode-A cluster address map (UID->position base, §5.2) */
	REMAPPR_TBL_CLUSTER_SEC = 22, /* cluster PSK for §6 election/roster MAC (N5b) */
	REMAPPR_TBL_LINK_PROFILE = 23, /* latency/link profile + knob overrides (§8, N6) */
	REMAPPR_TBL_AUTOCORRECT = 24, /* on-device autocorrect dictionary (§5.2-E) */
	REMAPPR_TBL_DONGLE = 25, /* 2.4 GHz dongle settings (device-config plan) */
	REMAPPR_TBL_RADIO = 26, /* a node's 2.4 GHz link settings (device-config plan) */
	REMAPPR_TBL_UPDATE = 27, /* firmware update settings (firmware update plan) */
	REMAPPR_TBL_JOYSTICK = 28, /* joystick axes + hat (input-layout plan §4) */
	REMAPPR_TBL_SENSOR = 29, /* sensor settings by registry id (sensor-settings plan §4) */
	REMAPPR_TBL_POWER = 30, /* idle / sleep / off timeouts (sleep-wake design) */
	REMAPPR_TBL_DISPLAY = 31, /* what each display shows (display part design §3) */
	REMAPPR_TBL_SLIDER = 32, /* what each slider does, per layer (slider part design §4b) */
	REMAPPR_TBL_ALT_REPEAT = 33, /* v1: u16 count followed by count pairs of u8 usages */
	/* 34 is the client definition directory (REMAPPR_TLIM_TBL_DEF_DIR). */
	REMAPPR_TBL_LIGHTING = 35, /* boot lighting state per target (device JSON v2 F6) */
};

/*
 * TBL_NAMES v1 wire layout (little-endian) — advisory display labels for macros
 * and composites so the app shows real DT names ("macro_hi") instead of the
 * synthetic macro_N / td_N / mm_N ids. OPTIONAL and WRITE-ONLY from firmware:
 * the firmware decoder never reads it (it carries no engine state), so it is
 * pure forward-compatible metadata for the app. `ref` keys the named entry the
 * decoder reconstructs — a macro index (kind MACRO) or the composite's sub_index
 * (kind TAPDANCE / MODMORPH).
 *
 *   u16 count
 *   repeat count:
 *     u8  kind        ; REMAPPR_NAME_KIND_*
 *     u8  reserved    ; 0
 *     u16 ref         ; macro_index | sub_index
 *     u8  name_len    ; bytes (<= 255)
 *     name_len × u8   ; UTF-8, NOT NUL-terminated
 */
#define REMAPPR_NAME_KIND_MACRO    0U
#define REMAPPR_NAME_KIND_TAPDANCE 1U
#define REMAPPR_NAME_KIND_MODMORPH 2U

/** Decoded blob header. */
struct remappr_blob_header {
	uint32_t magic;
	uint16_t schema_version;
	uint16_t min_reader_version;
	uint32_t config_version;   /* monotonic (§19) */
	uint32_t body_len;         /* bytes of tables after the header */
	uint32_t crc32;            /* CRC32 of the body bytes           */
};

/** Result / error codes. Negative = failure. */
enum remappr_config_result {
	REMAPPR_CONFIG_OK = 0,
	REMAPPR_CONFIG_ERR_TRUNCATED   = -1, /* buffer shorter than framing says */
	REMAPPR_CONFIG_ERR_MAGIC       = -2,
	REMAPPR_CONFIG_ERR_READER_VER  = -3, /* min_reader_version too new        */
	REMAPPR_CONFIG_ERR_CRC         = -4,
	REMAPPR_CONFIG_ERR_TABLE_FRAME = -5, /* a table length runs past the body */
	REMAPPR_CONFIG_ERR_MISSING     = -6, /* a required table is absent        */
	REMAPPR_CONFIG_ERR_TABLE_VER   = -7, /* unsupported table version         */
	REMAPPR_CONFIG_ERR_BOUNDS      = -8, /* a field/count exceeds a pool/limit */
	REMAPPR_CONFIG_ERR_REFERENCE   = -9, /* an index points outside its table */
	REMAPPR_CONFIG_ERR_CAPABILITY  = -10, /* a table needs absent board hardware (§4) */
	REMAPPR_CONFIG_ERR_BUDGET      = -11, /* a pool's used count exceeds capacity (§15) */
	REMAPPR_CONFIG_ERR_DEVICE      = -12, /* the config declares another device type */
};

/* ---- container codec ----------------------------------------------------- */

/** CRC32 (IEEE 802.3, reflected, poly 0xEDB88320). Pure, used for the body. */
uint32_t remappr_crc32(const uint8_t *data, size_t len);

/**
 * Parse + structurally validate a blob: magic, reader version, body length
 * fits @p len, every table frame stays within the body, and the body CRC32
 * matches. Fills @p out_header when non-NULL. Does NOT decode table contents.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_blob_validate(const uint8_t *buf, size_t len,
			  struct remappr_blob_header *out_header);

/** Read-only cursor over the tables of an already-validated blob. */
struct remappr_blob_iter {
	const uint8_t *body;
	uint32_t       body_len;
	uint32_t       offset;
};

/** Begin iterating tables. @p buf/@p len must have passed remappr_blob_validate. */
void remappr_blob_iter_init(struct remappr_blob_iter *it, const uint8_t *buf,
			    size_t len);

/**
 * Advance to the next table. On success sets @p id, @p version, @p data and
 * @p data_len to the table's framing/payload and returns true. Returns false
 * at the end of the body.
 */
bool remappr_blob_iter_next(struct remappr_blob_iter *it, uint16_t *id,
			    uint16_t *version, const uint8_t **data,
			    uint32_t *data_len);

/**
 * Find the first table with @p id in a validated blob. Returns its payload via
 * @p data/@p data_len/@p version, or false if absent.
 */
bool remappr_blob_find_table(const uint8_t *buf, size_t len, uint16_t id,
			     uint16_t *version, const uint8_t **data,
			     uint32_t *data_len);

/* ---- keymap decode ------------------------------------------------------- */

/*
 * Decode storage is caller-owned (no allocation). The decoder fills these pools
 * and points the resulting remappr_keymap at them. Sizes are the caller's
 * pools' capacities; decode fails with ERR_BOUNDS if the blob needs more.
 */
struct remappr_config_pools {
	struct remappr_behavior *behaviors; /* behavior_table records          */
	uint16_t                 behaviors_cap;

	struct remappr_behavior *cells;     /* expanded num_layers*num_positions */
	uint32_t                 cells_cap;

	struct remappr_combo    *combos;
	uint8_t                  combos_cap;

	uint16_t                *combo_positions; /* backing for combo position lists */
	uint16_t                 combo_positions_cap;

	/* Backing for positional hold-trigger lists (§28; TBL_POSHOLD). Optional:
	 * leave NULL / 0 when the blob has no positional-hold behaviors — the
	 * decoded behaviors then keep trigger_positions = NULL. */
	uint16_t                *trigger_positions;
	uint16_t                 trigger_positions_cap;

	/* Sub-behaviors referenced by composite cells (mod-morph etc., §43.3).
	 * Optional: leave NULL / 0 when no composite behavior is used. */
	struct remappr_behavior *subs;
	uint16_t                 subs_cap;

	/* Macros referenced by REMAPPR_BH_MACRO cells (§43.5). Optional: leave
	 * NULL / 0 when the blob has no TBL_MACRO. `macro_steps` is the shared
	 * backing pool the per-macro step lists point into. A REMAPPR_MACRO_CALL
	 * step's arg is another macro's index in this table; the decoder keeps
	 * any (the player skips a bad one), a host push is checked
	 * (remappr_config_check_macro_calls). */
	struct remappr_macro      *macros;
	uint16_t                   macros_cap;
	struct remappr_macro_step *macro_steps;
	uint16_t                   macro_steps_cap;

	/* Conditional layers (§44.3). Optional: leave NULL / 0 when the blob has
	 * no TBL_CONDITIONAL. `conditional_if` is the shared backing pool the
	 * per-conditional if-layer lists point into. */
	struct remappr_conditional *conditionals;
	uint8_t                     conditionals_cap;
	uint8_t                    *conditional_if;
	uint16_t                    conditional_if_cap;

	/* Key overrides (§43.5). Optional: leave NULL / 0 when
	 * the blob has no TBL_KEY_OVERRIDE. */
	struct remappr_key_override *key_overrides;
	uint8_t                      key_overrides_cap;

	/* Leader sequences (§43.5). Optional: leave NULL / 0 when the blob has no
	 * TBL_LEADER. `leader_usages` is the shared backing pool the per-sequence
	 * usage lists point into. */
	struct remappr_leader_seq *leaders;
	uint8_t                    leaders_cap;
	uint8_t                   *leader_usages;
	uint16_t                   leader_usages_cap;

	/* Rotary-encoder bindings (§4a; TBL_ENCODER). Optional: leave NULL / 0
	 * when the blob has no encoder table. Fixed-size records (each carries its
	 * three resolved output behaviors), so no separate backing-list pool. */
	struct remappr_encoder    *encoders;
	uint8_t                    encoders_cap;

	/* Slider bindings (slider part design §4b; TBL_SLIDER). Optional: leave
	 * NULL / 0 when the blob has no slider table. */
	struct remappr_slider_binding *sliders;
	uint8_t                        sliders_cap;
};

/**
 * Decode the keymap-producing tables (LAYER, BEHAVIOR, BINDING and the optional
 * SUBS, MACRO, POSHOLD, COMBO, CONDITIONAL, KEY_OVERRIDE, LEADER, ENCODER, SLIDER) of a
 * blob into engine-ready structs, writing into @p pools and filling @p out_km.
 * Validates the container first, then re-validates all bounds and references
 * (the §21 final gate) — including num_layers <= 255 and num_positions <=
 * REMAPPR_BEHAVIOR_POSITIONS_MAX (ERR_BOUNDS).
 *
 * Tables consumed outside the engine (RGB, MOUSE, CLUSTER, …) have their own
 * decoders and are ignored here per forward-compat rules.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_keymap(const uint8_t *buf, size_t len,
				 const struct remappr_config_pools *pools,
				 struct remappr_keymap *out_km);

/**
 * Check a blob's keymap tables as remappr_config_decode_keymap would decode
 * them at @p pools' capacities, without writing any pool or keymap (only the
 * `_cap` fields of @p pools are read). For a host push, before activation:
 * also refuses more combos than the engine tracks (REMAPPR_BEHAVIOR_COMBO_MAX)
 * or more than 32 conditionals (the engine's u32 active mask), which a stored
 * config may still carry and the engine ignores.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_check_keymap(const uint8_t *buf, size_t len,
				const struct remappr_config_pools *pools);

/** Optional geometry and combo exclusions for layered button maps. A non-NULL
 * direct array has max_positions entries, set for direct-action buttons. */
struct remappr_input_bounds {
	uint16_t max_positions;
	uint8_t max_layers;
	const bool *direct;
};

/** Check a candidate without borrowing the running engine's decode storage. */
int remappr_config_check_input_keymap(const uint8_t *buf, size_t len,
				      const struct remappr_config_pools *pools,
				      const struct remappr_input_bounds *bounds);

/**
 * Encode a live keymap back into an RMBC blob (inverse of decode_keymap): emits
 * LAYER + BEHAVIOR + BINDING, plus SUBS / MACRO / POSHOLD when the keymap uses
 * them, with an identity binding (BEHAVIOR = cells[] verbatim, BINDING = 0..N).
 * Lets a node materialize its built-in (DT-derived) keymap as a stored config
 * the app can read and round-trip (§19/§24). The blob is self-validating: feed
 * it straight back to remappr_config_decode_keymap.
 *
 * @return the blob length in bytes (> 0), or a negative remappr_config_result
 *         (ERR_BOUNDS for an empty keymap, ERR_BUDGET if @p cap is too small).
 */
int remappr_config_encode_keymap(const struct remappr_keymap *km, uint8_t *buf,
				 size_t cap, uint32_t config_version);

/* ---- macro secrets redaction (§17) -------------------------------------- */

/**
 * Zero, in @p data (a chunk of an already-validated blob spanning blob bytes
 * [@p off, @p off + @p n)), the step bytes of every macro flagged
 * REMAPPR_MACRO_FLAG_PRIVATE in a TBL_MACRO v2 table — so a write-only macro's
 * keystroke payload is never returned over the control read path (§17). Macro
 * structural fields (counts, num_steps, flags) are preserved: the host still
 * sees a private macro's shape, just not its contents. A no-op when the blob has
 * no macro table or carries only the legacy v1 (flag-less) table. Safe to call
 * in place (@p data may alias @p blob): only step bytes are touched, never the
 * headers the walk reads.
 */
void remappr_config_redact_private_macros(const uint8_t *blob, size_t blob_len,
					  uint32_t off, uint8_t *data, size_t n);

/*
 * Zero the §6 cluster PSK (TBL_CLUSTER_SEC) inside a chunk of the active blob,
 * for the same read-back path as the private-macro scrub above: READ_CONFIG_CHUNK
 * is unsealed, and the key authenticates election/roster messages. The table
 * header survives — a host may know the cluster is authenticated — but the key
 * bytes never leave the device. A no-op when the blob carries no PSK. Safe to
 * call in place (@p data may alias @p blob).
 */
void remappr_config_redact_cluster_psk(const uint8_t *blob, size_t blob_len,
				       uint32_t off, uint8_t *data, size_t n);

/**
 * The header CRC32 @p blob would have with every TBL_CLUSTER_SEC payload zeroed:
 * the config's identity across a cluster, which CONFIG_SYNC serves with the key
 * blanked and each member fills with its own (device JSON v2 F7). Equal to the
 * header CRC when the blob holds no key. Computed from the header CRC and the
 * key bytes alone (CRC32 is affine), so the blob is not re-read in full.
 */
uint32_t remappr_config_key_view_crc(const uint8_t *blob, size_t len);

/**
 * Put the cluster key of @p own (the node's current blob) into the first
 * TBL_CLUSTER_SEC of @p blob (a pulled, key-blanked blob) and fix @p blob's
 * header CRC. A no-op when @p own holds no key or the payload sizes differ.
 */
void remappr_config_splice_cluster_psk(uint8_t *blob, size_t len, const uint8_t *own,
				       size_t own_len);

/* ---- per-key RGB decode (§7 per-key RGB, M12.5) -------------------------- */

/*
 * TBL_RGB v1 wire layout (little-endian), the per-key static color map:
 *
 *   u8  mode            0 = disabled (effects only), 1 = per-key static map
 *   u8  flags           bit0 = per_layer (else one flat map for every layer)
 *   u8  num_layers      colors layers (1 when !per_layer)
 *   u8  _pad
 *   u16 num_positions   keys
 *   u16 _pad
 *   u8  colors[num_layers * num_positions * 3]   row-major RGB888 [layer][pos]
 *
 * The map is consumed by the LED driver, not the behavior engine, so it decodes
 * separately from the keymap.
 */
#define REMAPPR_RGB_TBL_HDR_LEN 8U

enum remappr_rgb_blob_mode {
	REMAPPR_RGB_MODE_DISABLED = 0, /* effects only — no per-key map */
	REMAPPR_RGB_MODE_PER_KEY  = 1, /* render the static per-key map  */
};

#define REMAPPR_RGB_TBL_FLAG_PER_LAYER (1u << 0)

/**
 * Decode the optional TBL_RGB per-key color map of a validated blob into
 * @p colors (capacity @p colors_cap cells) and fill @p out_map. When the table
 * is absent or its mode is DISABLED, @p out_map is zeroed (colors = NULL) and
 * OK is returned — per-key RGB is simply off. Bounds and the cell count are
 * re-validated (the §21 final gate).
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_rgb(const uint8_t *buf, size_t len,
			      struct remappr_rgb *colors, uint32_t colors_cap,
			      struct remappr_rgb_keymap *out_map);

/*
 * TBL_LIGHTING v1 wire layout: the lighting state each target starts in, after
 * boot and after every COMMIT (device JSON v2 F6, `lighting.underglow` /
 * `lighting.backlight`). OPTIONAL: an absent table leaves the effects as the
 * firmware starts them.
 *
 *   u8 count
 *   repeat count (6 bytes each):
 *     u8 target  ; enum remappr_lighting_target (underglow 0, backlight 1, ...)
 *     u8 effect  ; enum remappr_rgb_effect (off, solid, breathing, rainbow,
 *                ; cycle, gradient)
 *     u8 hue, u8 sat, u8 val, u8 speed
 *
 * An entry with a target or effect this firmware does not know is skipped, not
 * refused, so a newer compiler's table still sets what this firmware can show.
 */
#define REMAPPR_LIGHTING_ENTRY_LEN 6U

/** One decoded TBL_LIGHTING entry. */
struct remappr_lighting_default {
	uint8_t target; /* enum remappr_lighting_target */
	uint8_t effect; /* enum remappr_rgb_effect */
	uint8_t hue;
	uint8_t sat;
	uint8_t val;
	uint8_t speed;
};

/**
 * Decode the optional TBL_LIGHTING table into @p out (up to @p cap known
 * entries; unknown targets / effects are skipped). @p count gets the number
 * written; 0 when the table is absent.
 *
 * @return REMAPPR_CONFIG_OK, or ERR_TABLE_VER / ERR_TABLE_FRAME.
 */
int remappr_config_decode_lighting(const uint8_t *buf, size_t len,
				   struct remappr_lighting_default *out, uint8_t cap,
				   uint8_t *count);

/* ---- mouse / pointer config decode (§15 pointer, §4b) ------------------- */

/*
 * TBL_MOUSE v1 wire layout (little-endian) — pointer/mouse-node settings a
 * config declares for the pointing device: sensor resolution plus a pointer
 * acceleration curve. OPTIONAL: an absent table leaves the pointer on its
 * built-in defaults. Consumed by the pointer driver, not the behavior engine,
 * so it decodes separately from the keymap (like TBL_RGB).
 *
 *   u16 cpi                    ; sensor resolution (counts/inch); 0 = keep default
 *   u16 auto_layer_timeout_ms  ; pointer-idle ms before &autolayer pops; 0 = build default
 *   u8  accel_point_count      ; acceleration-curve points (may be 0)
 *   u8  flags                  ; v1: reserved (read as 0)
 *                              ; v2: REMAPPR_MOUSE_FLAG_* (invert X/Y/wheel/
 *                              ;     hwheel, swap X/Y); unknown bits ignored
 *   repeat accel_point_count:
 *     u16 speed_in             ; input speed threshold (counts per sample)
 *     u16 mult_x100            ; output multiplier ×100 (100 = 1.0×)
 *   v2 and up, after the points (REMAPPR_MOUSE_TBL_V2_TAIL_LEN bytes):
 *     u8  scroll_divisor       ; wheel counts per reported step, 0..16 (0 = 1)
 *     u8  reserved             ; 0
 *     u8  button_map[8]        ; physical button i reports as button_map[i]
 *                              ; (0..7), or 0xFF to drop it
 *   v3, after the v2 tail (REMAPPR_MOUSE_TBL_V3_TAIL_LEN bytes; input-layout
 *   plan §3):
 *     u8  dpi_stage_count      ; 0..REMAPPR_MOUSE_DPI_STAGES_MAX (0 = none)
 *     u8  dpi_stage            ; the stage the mouse starts on (< count)
 *     u16 dpi_stages[5]        ; non-zero for each listed stage, rest 0
 *   v4, after the v3 tail (REMAPPR_MOUSE_TBL_V4_TAIL_LEN bytes; device JSON v2
 *   F3):
 *     u16 report_rate_hz       ; the report rate the mouse starts at; 0 =
 *                              ; unpaced. A rate set over the control plane
 *                              ; (SET_REPORT_RATE) is kept on the device and
 *                              ; wins over this one.
 *
 * Table version 2 carries the v2 tail, version 3 the v2 and v3 tails, version 4
 * all three; a compiler writes
 * the lowest version its fields need, so a config stays readable by firmware
 * that only knows the older one (it refuses a newer table and keeps its
 * defaults). With stages listed the mouse starts on dpi_stages[dpi_stage]; a
 * compiler also writes that value as cpi.
 */
#define REMAPPR_MOUSE_TBL_HDR_LEN     6U
#define REMAPPR_MOUSE_TBL_V2_TAIL_LEN 10U
#define REMAPPR_MOUSE_TBL_V3_TAIL_LEN 12U
#define REMAPPR_MOUSE_TBL_V4_TAIL_LEN 2U

/** Decoded TBL_MOUSE pointer settings. @ref accel points into a caller-provided
 *  pool and is NULL when @ref accel_point_count is 0. A version-1 table (or an
 *  absent one) decodes the v2 fields to the identity: flags 0, divisor 0,
 *  button_map[i] = i; below version 3 there are no DPI stages. */
struct remappr_mouse_config {
	uint16_t cpi;                   /* sensor resolution; 0 = keep default    */
	uint16_t auto_layer_timeout_ms; /* &autolayer idle; 0 = build default      */
	uint8_t  flags;                 /* REMAPPR_MOUSE_FLAG_* (v2)              */
	uint8_t  accel_point_count;
	struct remappr_mouse_accel_point *accel;
	uint8_t  scroll_divisor;        /* 0/1 = 1:1 (v2)                         */
	uint8_t  button_map[REMAPPR_MOUSE_BUTTONS]; /* (v2)                       */
	uint8_t  dpi_stage_count;       /* 0 = no stages (v3)                     */
	uint8_t  dpi_stage;             /* the starting stage (v3)                */
	uint16_t dpi_stages[REMAPPR_MOUSE_DPI_STAGES_MAX]; /* (v3)                */
	uint16_t report_rate_hz;        /* 0 = unpaced (v4)                       */
};

/**
 * Decode the optional TBL_MOUSE pointer settings of a validated blob into
 * @p out_cfg, copying up to @p accel_cap acceleration points into @p accel.
 * When the table is absent, @p out_cfg is zeroed (accel = NULL) and OK is
 * returned — the pointer simply keeps its built-in defaults. Bounds and the
 * point count are re-validated (the §21 final gate).
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_mouse(const uint8_t *buf, size_t len,
				struct remappr_mouse_accel_point *accel,
				uint32_t accel_cap,
				struct remappr_mouse_config *out_cfg);

/* ---- cluster address map decode (§5.2 mode-A) --------------------------- */

/*
 * TBL_CLUSTER v1 wire layout (little-endian) — the coordinator's map from each
 * cluster node's stable hardware UID to where that node's inputs land in the
 * whole-cluster address space, so a mode-A follower can forward raw physical
 * positions and the coordinator resolves them against one cluster keymap
 * (architecture plan §5.2). OPTIONAL: an absent table means no mode-A cluster is
 * declared and every link stays mode-B (resolved HID). Consumed by the node-bus
 * merge layer, not the local behavior engine, so it decodes standalone (like
 * TBL_MOUSE). Short-ids are assigned dynamically at join and are NOT stable, so
 * the key is the hardware UID (carried in HELLO).
 *
 *   u8  node_count
 *   u8  flags                  ; reserved (0)
 *   repeat node_count:
 *     u8  uid_len              ; valid bytes of uid (<= REMAPPR_CLUSTER_UID_MAX)
 *     u8  uid[16]             ; hardware UID, zero-padded
 *     u16 position_base        ; absolute cluster position of this node's pos 0
 *     u8  rows
 *     u8  cols
 *     u16 encoder_base         ; absolute encoder-index base
 *     u16 pointer_base         ; absolute pointer-index base
 */
#define REMAPPR_CLUSTER_TBL_HDR_LEN 2U
#define REMAPPR_CLUSTER_UID_MAX     16U /* matches REMAPPR_HELLO_UID_MAX */
#define REMAPPR_CLUSTER_NODE_WIRE   25U /* per-entry byte stride */

/*
 * TBL_CLUSTER v2 (§5.3 side-stable numbering, GET_LIMITS bit 23) adds the side
 * map. The v1 node entries are unchanged; the header grows by two bytes and the
 * side entries follow the node entries:
 *
 *   u8  node_count
 *   u8  flags                  ; reserved (0)
 *   u8  side_count
 *   u8  reserved               ; 0
 *   repeat node_count:   the v1 25-byte node entry
 *   repeat side_count:
 *     u8 side                  ; REMAPPR_SIDE_*, strictly ascending, not 0xFF
 *     u8 rows
 *     u8 cols
 *     u8 encoder_count
 *     u8 slider_count
 *
 * Bases are implicit: each side starts where the sides before it end, in every
 * address space (positions rows x cols, encoders, sliders).
 */
#define REMAPPR_CLUSTER_TBL_V2_HDR_LEN 4U
#define REMAPPR_CLUSTER_SIDE_WIRE      5U

// pattern-check: skip plain wire-shaped POD structs for the side map
/** One side of a TBL_CLUSTER v2 side map. */
struct remappr_cluster_side {
	uint8_t side;
	uint8_t rows;
	uint8_t cols;
	uint8_t encoder_count;
	uint8_t slider_count;
};

/** Where one side's inputs land in the cluster address spaces. */
struct remappr_cluster_side_range {
	uint16_t position_base;
	uint16_t position_span;
	uint16_t encoder_base;
	uint8_t  encoder_count;
	uint8_t  slider_base;
	uint8_t  slider_count;
};

/** One cluster node's address-space assignment, keyed by hardware UID. */
// pattern-check: skip one u8 added into the existing padding byte of a POD struct
struct remappr_cluster_node {
	uint8_t  uid_len;
	uint8_t  uid[REMAPPR_CLUSTER_UID_MAX];
	/* Encoders placed for this node by remappr_cluster_place_encoders()
	 * (0 = no encoder range; not on the TBL_CLUSTER wire). Sits in what was
	 * padding, so the struct size is unchanged. */
	uint8_t  encoder_count;
	uint16_t position_base; /* absolute cluster position of local position 0 */
	uint8_t  rows;
	uint8_t  cols;
	uint16_t encoder_base;  /* absolute encoder-index base */
	uint16_t pointer_base;  /* absolute pointer-index base */
	/* Sliders placed for this node by remappr_cluster_place_sliders() from
	 * its HELLO slider count (slider cluster proposal A2). Host-side only:
	 * not on the TBL_CLUSTER wire, 0 / 0 = none. */
	uint8_t  slider_base;   /* cluster slider index of its slider 0 */
	uint8_t  slider_count;
};

/** Decoded TBL_CLUSTER. @ref nodes points into a caller pool, NULL when empty. */
struct remappr_cluster_config {
	uint8_t flags;      /* reserved (0) */
	uint8_t node_count;
	struct remappr_cluster_node *nodes;
};

/**
 * Decode the optional TBL_CLUSTER map of a validated blob into @p out_cfg,
 * copying up to @p nodes_cap entries into @p nodes. When the table is absent,
 * @p out_cfg is zeroed (nodes = NULL) and OK is returned — no mode-A cluster is
 * declared. Bounds and the node count are re-validated (the §21 final gate).
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_cluster(const uint8_t *buf, size_t len,
				  struct remappr_cluster_node *nodes,
				  uint32_t nodes_cap,
				  struct remappr_cluster_config *out_cfg);

/* ---- cluster security key decode (§6 election/roster MAC, N5b) ---------- */

/*
 * TBL_CLUSTER_SEC v1 wire layout — a single 16-byte cluster pre-shared key that
 * the §6 election/roster control plane authenticates with (HMAC-SHA256). Unlike
 * the per-node TBL_PERSONALITY, this table is CLUSTER-SCOPED: byte-identical on
 * every node, minted once by the app builder (CSPRNG) and replicated cluster-wide
 * by config-sync (§19). OPTIONAL: an absent table means the cluster runs
 * unauthenticated, so the MAC gate stays off and the wire is byte-identical to a
 * pre-N5b blob (a bench cluster stays frictionless).
 *
 *   u8 psk[16]
 */
#define REMAPPR_CLUSTER_PSK_LEN 16U

/**
 * Decode the optional TBL_CLUSTER_SEC table's 16-byte cluster PSK into @p out
 * (REMAPPR_CLUSTER_PSK_LEN bytes). Sets *@p present true iff a PSK is carried; an
 * absent table leaves @p out zeroed and *@p present false (unauthenticated
 * cluster). @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_TABLE_VER, or
 * REMAPPR_CONFIG_ERR_TABLE_FRAME for a truncated key.
 */
int remappr_config_decode_cluster_psk(const uint8_t *buf, size_t len,
				      uint8_t out[REMAPPR_CLUSTER_PSK_LEN],
				      bool *present);

/* ---- autocorrect dictionary decode (§5.2-E) ----------------------------- */

/*
 * TBL_AUTOCORRECT v1 wire layout — the serialized autocorrect trie, carried
 * verbatim as an opaque byte string (format in lib/autocorrect/include/remappr/autocorrect.h):
 *
 *   u8 trie[]
 *
 * OPTIONAL, and an EMPTY table is meaningful: it clears the dictionary without
 * the app having to drop the table from the blob.
 */

/**
 * Point @p dict at the optional TBL_AUTOCORRECT payload, INSIDE @p buf — the
 * matcher walks the dictionary in place, so on a device whose active config
 * lives in flash it costs no RAM. @p buf must therefore outlive every use.
 *
 * An absent or empty table leaves *@p dict NULL and *@p dict_len 0 (no
 * correction). The trie's STRUCTURE is not checked here — that would couple the
 * blob codec to lib/autocorrect; the engine validates at bind time and refuses a
 * dictionary that fails. @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_BOUNDS for
 * a NULL out-param, or REMAPPR_CONFIG_ERR_TABLE_VER.
 */
int remappr_config_decode_autocorrect(const uint8_t *buf, size_t len,
				      const uint8_t **dict, uint32_t *dict_len);

/* ---- link/latency profile decode (§8, N6) ------------------------------- */

/*
 * TBL_LINK_PROFILE v1 wire layout — a base profile selector plus optional
 * per-knob override records (the timing-defaults pattern). OPTIONAL: an absent
 * table resolves to the balanced profile, whose knobs are bit-identical to
 * today's compile-time defaults (the plan's default-equivalence invariant), so
 * the wire stays byte-identical to a pre-N6 blob.
 *
 *   u8  profile_id                 (enum remappr_link_profile_id)
 *   u8  override_count
 *   override_count x {
 *       u8  knob                   (enum remappr_link_profile_knob)
 *       u32 value  (LE)            (replaces that knob; range-checked at decode)
 *   }
 */
#define REMAPPR_LINK_PROFILE_TBL_HDR_LEN 2U
#define REMAPPR_LINK_PROFILE_OVR_WIRE    5U
#define REMAPPR_LINK_PROFILE_OVR_MAX     9U /* == REMAPPR_LPK_COUNT */

struct remappr_link_profile;

/**
 * Decode the optional TBL_LINK_PROFILE table into the fully-resolved effective
 * knobs @p out (base profile + overrides, validated against the firmware
 * constraint table). Sets *@p present true iff the table is carried; an absent
 * table leaves @p out = the balanced default and *@p present false. @return
 * REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_TABLE_VER, REMAPPR_CONFIG_ERR_TABLE_FRAME
 * (truncated), or REMAPPR_CONFIG_ERR_BOUNDS (an unknown profile/knob or an
 * out-of-range / dependency-violating value — the app must not submit it).
 */
int remappr_config_decode_link_profile(const uint8_t *buf, size_t len,
				       struct remappr_link_profile *out,
				       bool *present);

/**
 * Find the cluster node whose hardware UID matches (@p uid, @p uid_len) in a
 * decoded @p cfg, or NULL if none — the coordinator's UID -> position-base
 * lookup (a node absent from the map has its mode-A events dropped, §5.2).
 */
const struct remappr_cluster_node *remappr_cluster_find(
	const struct remappr_cluster_config *cfg,
	const uint8_t *uid, uint8_t uid_len);

/**
 * Outcome of resolving a mode-A follower's raw physical position against the
 * cluster map (§5.2). A non-OK status is a *drop* the coordinator counts per
 * reason (the "dropped with a diagnostics counter" the plan calls for), never an
 * error the caller must abort on.
 */
enum remappr_cluster_resolve_status {
	REMAPPR_CLUSTER_RESOLVE_OK = 0,   /**< abs_pos_out is the cluster position */
	REMAPPR_CLUSTER_RESOLVE_NO_NODE,  /**< source UID absent from the map — drop */
	REMAPPR_CLUSTER_RESOLVE_OOB,      /**< local position past the node's rows*cols — drop */
};

/**
 * Resolve a mode-A follower's node-relative key position to its absolute
 * position in the whole-cluster address space: look the source up by hardware
 * UID (@ref remappr_cluster_find), bound @p local_pos against that node's
 * rows*cols, then add its @ref remappr_cluster_node.position_base. The pure
 * coordinator resolve step (§5.2) — its live caller (the node-bus RX merge,
 * which maps a source short-id to its UID and hands @p abs_pos_out to the
 * cluster keymap) lands with the engine wiring.
 *
 * Only key positions are resolved here; encoder/pointer bases follow with the
 * mouse/encoder forward path. @p abs_pos_out is written only on OK.
 *
 * @return REMAPPR_CLUSTER_RESOLVE_OK, or NO_NODE / OOB (both a silent drop).
 */
enum remappr_cluster_resolve_status remappr_cluster_resolve(
	const struct remappr_cluster_config *cfg,
	const uint8_t *uid, uint8_t uid_len,
	uint16_t local_pos, uint16_t *abs_pos_out);

/**
 * Resolve @p local_pos against an already-found cluster @p node — the same bound
 * (@p local_pos vs rows*cols) + add @ref remappr_cluster_node.position_base as
 * @ref remappr_cluster_resolve, minus the UID lookup. The live coordinator RX
 * path caches the @ref remappr_cluster_node pointer per source at join (short-id
 * -> node) and calls this once per input event, so the O(node_count) UID search
 * runs only at join, never on the fast path. @ref remappr_cluster_resolve is the
 * one-shot convenience (find + this) for callers holding only a UID.
 *
 * A NULL @p node yields NO_NODE, so a cache miss drops with the same status as a
 * UID absent from the map. @p abs_pos_out is written only on OK.
 *
 * @return REMAPPR_CLUSTER_RESOLVE_OK, or NO_NODE / OOB (both a silent drop).
 */
enum remappr_cluster_resolve_status remappr_cluster_resolve_node(
	const struct remappr_cluster_node *node,
	uint16_t local_pos, uint16_t *abs_pos_out);

/**
 * Outcome of validating a decoded cluster map against the coordinator's
 * whole-cluster keymap (§5.2 / §21 final gate). A non-OK map is a configuration
 * error the coordinator refuses, not a per-event drop.
 */
enum remappr_cluster_validate_status {
	REMAPPR_CLUSTER_VALIDATE_OK = 0,   /**< every node fits and none overlap */
	REMAPPR_CLUSTER_VALIDATE_OOB,      /**< a node's position range exceeds num_positions */
	REMAPPR_CLUSTER_VALIDATE_OVERLAP,  /**< two nodes claim overlapping cluster positions */
};

/**
 * Validate that a decoded cluster map is self-consistent and addressable by a
 * keymap of @p num_positions cells: every node's [position_base, position_base +
 * rows*cols) range must fit within @p num_positions (else @ref
 * remappr_cluster_resolve would produce positions the keymap cannot hold), and no
 * two nodes' ranges may overlap (an overlap silently shadows one node's keys onto
 * another's cluster cells). The complement to @ref remappr_cluster_resolve — run
 * once when a mode-A coordinator loads its config, before any RX resolve. Nodes
 * with a zero-key range (rows*cols == 0) neither overrun nor overlap.
 *
 * @p bad_node_out (optional; may be NULL) receives the index of the offending
 * node on a non-OK result — for an overlap, the later of the two.
 *
 * @return REMAPPR_CLUSTER_VALIDATE_OK, or OOB / OVERLAP.
 */
enum remappr_cluster_validate_status remappr_cluster_validate(
	const struct remappr_cluster_config *cfg,
	uint16_t num_positions, uint8_t *bad_node_out);

/**
 * Decode the side map of a TBL_CLUSTER v2 into @p sides (capacity @p cap). A
 * v1 table or an absent one has no side map: OK with @p *count 0.
 *
 * @return REMAPPR_CONFIG_OK, ERR_TABLE_FRAME (overruns the table), ERR_BOUNDS
 * (more sides than @p cap, a side of 0xFF, sides not strictly ascending, or a
 * map past the u16 position / u8 encoder / u8 slider space).
 */
int remappr_config_decode_cluster_sides(const uint8_t *buf, size_t len,
					struct remappr_cluster_side *sides, uint8_t cap,
					uint8_t *count);

/**
 * Look up @p side in a side map (ascending, as decoded) and write its range in
 * every address space to @p out: each base is the sum of the spans before it.
 *
 * @return true when @p side is in the map. On false, @p out holds the map's end
 * in each space (spans 0): the floor a node with no side range is placed above.
 */
bool remappr_cluster_side_range(const struct remappr_cluster_side *sides, uint8_t count,
				uint8_t side, struct remappr_cluster_side_range *out);

/* pattern-check: skip pure allocator declared beside find/resolve/validate */
/**
 * Outcome of PLACING a node in the cluster address space from the geometry it
 * declared about itself at join (§N4c self-describing join). Placement is what
 * lets a coordinator admit a follower no static TBL_CLUSTER entry mentions.
 */
enum remappr_cluster_place_status {
	REMAPPR_CLUSTER_PLACE_OK = 0,      /**< a new range was assigned */
	REMAPPR_CLUSTER_PLACE_PRESENT,     /**< this UID already holds a range */
	REMAPPR_CLUSTER_PLACE_EINVAL,      /**< bad UID, or a zero-key geometry */
	REMAPPR_CLUSTER_PLACE_FULL,        /**< the node pool has no free entry */
	REMAPPR_CLUSTER_PLACE_NO_SPACE,    /**< the range would not fit num_positions */
};

/**
 * Place a node declaring a @p rows x @p cols key space into @p cfg, appending it
 * to the caller pool @p cfg->nodes (capacity @p nodes_cap) and assigning it a
 * position base.
 *
 * The base is FIRST FIT from @p floor — the coordinator's own key space, which
 * occupies the bottom of the cluster keymap — upward: the first gap between
 * claimed ranges the node fits in, else the space above the highest range.
 * Filling gaps is what makes swapping modules sustainable: a range released by
 * @ref remappr_cluster_unplace is reclaimed by the next node of its size instead
 * of the address space only ever growing. The chosen range never overlaps a live
 * one, so the map stays disjoint by construction and a placement needs no
 * @ref remappr_cluster_validate pass against its peers; the keymap-fit half of
 * that gate is applied here instead, against @p num_positions.
 *
 * Idempotent per UID: a node already in @p cfg (a re-join) keeps the range it
 * holds and is reported as PRESENT, never given a second one.
 *
 * Encoder and pointer bases are left 0 — those address spaces are not placed
 * until the mouse/encoder forward path lands.
 *
 * @p out_node (optional; may be NULL) receives the placed — or already-present —
 * node on OK / PRESENT.
 *
 * @return REMAPPR_CLUSTER_PLACE_OK / PRESENT, or EINVAL / FULL / NO_SPACE (all of
 * which leave @p cfg untouched; the caller then keeps the node out of mode A).
 */
enum remappr_cluster_place_status remappr_cluster_place(
	struct remappr_cluster_config *cfg, uint8_t nodes_cap,
	const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
	uint16_t num_positions, uint16_t floor,
	const struct remappr_cluster_node **out_node);
/* pattern-check: skip release half of the existing place() allocator pair */

/**
 * Release the range held by the node with hardware UID (@p uid, @p uid_len),
 * removing it from @p cfg and compacting the pool — the complement of @ref
 * remappr_cluster_place. Called when a placed follower departs for good (a module
 * unplugged from a modular board), so its address space returns to the pool for
 * the next node to claim; without it a coordinator that outlives several module
 * swaps eventually has nowhere left to place anyone.
 *
 * Only nodes PLACED at runtime should be released — a statically mapped node's
 * entry is the config's, not the join's, and re-appears on the next config load
 * regardless.
 *
 * @return true if a node was released, false if no entry matched.
 */
bool remappr_cluster_unplace(struct remappr_cluster_config *cfg,
			     const uint8_t *uid, uint8_t uid_len);

/**
 * Give an already-placed @p node a range in the cluster ENCODER index space,
 * sized by the @p encoder_count it declared at join. The encoder space is
 * addressed separately from key positions (an encoder is identified by index,
 * not by a matrix cell), so it gets its own first-fit pass: the first gap from
 * @p floor — the coordinator's own encoders, which occupy the bottom — that the
 * node fits in, bounded by @p num_encoders.
 *
 * Split from @ref remappr_cluster_place because a node may place its keys and
 * still have no encoders; a @p encoder_count of 0 is a successful no-op leaving
 * encoder_base 0.
 *
 * The placed count is recorded in remappr_cluster_node.encoder_count, so later
 * placements avoid the node's whole range. A statically mapped node (TBL_CLUSTER
 * carries no count) is taken to occupy just its base index.
 *
 * @return true when @p node holds an encoder range afterwards (including the
 * empty case), false when it does not fit @p num_encoders, exceeds the u8 encoder
 * index space, or on a bad argument.
 */
bool remappr_cluster_place_encoders(struct remappr_cluster_config *cfg,
				    struct remappr_cluster_node *node,
				    uint16_t encoder_count, uint16_t num_encoders,
				    uint16_t floor);

/**
 * Resolve a mode-A follower's node-relative ENCODER index to its absolute index
 * in the whole-cluster encoder space: add the node's @ref
 * remappr_cluster_node.encoder_base. The key-position counterpart is @ref
 * remappr_cluster_resolve_node.
 *
 * A node placed by remappr_cluster_place_encoders() has a known count, so an
 * index past it is OOB (it would alias the next node's encoders). A statically
 * mapped node has no count on the wire to bound against, so an index it never
 * declared resolves to an absolute index that is simply unbound in the
 * coordinator's encoder table — the engine ignores it. The u16 space itself is
 * always bounded.
 *
 * @return REMAPPR_CLUSTER_RESOLVE_OK (writing @p abs_index_out), NO_NODE for a
 * NULL @p node, or OOB when the index is past a placed node's count or the sum
 * leaves the index space.
 */
enum remappr_cluster_resolve_status remappr_cluster_resolve_encoder(
	const struct remappr_cluster_node *node,
	uint16_t local_index, uint16_t *abs_index_out);

/**
 * Give an already-placed @p node a range in the cluster SLIDER space (the
 * index TBL_SLIDER's `slider` byte names), sized by the @p slider_count it
 * declared in its HELLO: first fit from @p floor (the coordinator's own SLIDER
 * parts, which take the bottom), bounded by @p num_sliders. Like encoders, a
 * count of 0 is a successful no-op.
 *
 * @return true when @p node holds a slider range afterwards (including the
 * empty case), false when it does not fit or on a bad argument.
 */
bool remappr_cluster_place_sliders(struct remappr_cluster_config *cfg,
				   struct remappr_cluster_node *node,
				   uint8_t slider_count, uint16_t num_sliders, uint8_t floor);

/**
 * A mode-A follower's slider @p local_rank as its cluster slider index: its
 * node's slider_base plus the rank. OOB past the node's placed count (a node
 * that placed none has none), NO_NODE for a NULL @p node.
 */
enum remappr_cluster_resolve_status remappr_cluster_resolve_slider(
	const struct remappr_cluster_node *node, uint8_t local_rank, uint8_t *abs_out);

/* ---- personality decode (§29, Phase D) ---------------------------------- */

/*
 * TBL_PERSONALITY v1 wire layout (little-endian): the personality a config
 * declares this node should boot as. The role manager resolves it against the
 * board's capabilities.
 *
 *   u8  personality   enum remappr_personality
 *   u8  role_flags     node-bus role override (§N4b; was _reserved0, = 0)
 *   u8  fwd_mode       input-forwarding mode (§N4c; was _reserved1 low, = 0)
 *   u8  cluster_mode   REMAPPR_CLUSTER_MODE_* (universal device model §5.4;
 *                      was _reserved = 0, so 0 = AUTO); gated by GET_LIMITS
 *                      feature bit REMAPPR_CTRL_FEAT_CLUSTER_MODE
 *
 * Only the first byte is required; trailing bytes are reserved and skipped, so a
 * future producer may append fields without a version bump. The table is
 * OPTIONAL — an absent table yields REMAPPR_PERSONALITY_UNKNOWN, and old
 * firmware skips the unknown table id entirely (forward-compat, §19).
 *
 * role_flags (byte 1) declares the input-consuming node-bus role, taking
 * precedence over the compile-time CONFIG_REMAPPR_NODE_BUS_MAIN pin. It reuses
 * the old _reserved0 byte append-only, so an omitted or zero byte (every blob
 * built before §N4b) reads as VALID-clear = "unset", leaving the Kconfig default.
 *
 * fwd_mode (byte 2) selects how a follower forwards input: RESOLVED (mode B — the
 * follower resolves its own keymap and forwards HID usages, today's behavior) or
 * PHYSICAL (mode A — the follower forwards raw matrix positions and the
 * coordinator resolves them through a cluster keymap, TBL_CLUSTER). It reuses the
 * low byte of the old _reserved1 field append-only, so an omitted or zero byte
 * (every pre-§N4c blob) reads as RESOLVED = mode B.
 */
#define REMAPPR_PERSONALITY_TBL_MIN_LEN 1U

/* role_flags byte layout (TBL_PERSONALITY byte REMAPPR_PERSONALITY_ROLE_OFF). */
#define REMAPPR_PERSONALITY_ROLE_OFF 1U     /* byte offset of role_flags */
#define REMAPPR_CFG_ROLE_VALID       0x01U  /* the role field is authoritative */
#define REMAPPR_CFG_ROLE_COORD       0x02U  /* when VALID: 1 coordinator, 0 follower */

/* fwd_mode byte layout (TBL_PERSONALITY byte REMAPPR_PERSONALITY_FWD_OFF, §N4c). */
#define REMAPPR_PERSONALITY_FWD_OFF  2U     /* byte offset of fwd_mode */
#define REMAPPR_FWD_MODE_RESOLVED    0U     /* mode B: follower forwards resolved HID (default) */
#define REMAPPR_FWD_MODE_PHYSICAL    1U     /* mode A: follower forwards raw matrix positions */

/* cluster_mode byte (TBL_PERSONALITY byte 3, §5.4); values REMAPPR_CLUSTER_MODE_*
 * in <remappr/cluster_id.h>. */
#define REMAPPR_PERSONALITY_CLUSTER_MODE_OFF 3U
/* cluster_power byte (TBL_PERSONALITY byte 4, §5.8); values REMAPPR_CLUSTER_POWER_*
 * in <remappr/cluster_id.h>; gated by REMAPPR_FEAT_CLUSTER_POWER. */
#define REMAPPR_PERSONALITY_CLUSTER_POWER_OFF 4U

/**
 * Decode the optional TBL_PERSONALITY table of a validated blob into @p out. An
 * absent table sets @p out to REMAPPR_PERSONALITY_UNKNOWN and returns OK. An
 * unrecognized personality value is passed through verbatim (the role manager,
 * not the codec, decides whether it can be honored), so a newer config degrades
 * gracefully on older firmware rather than failing to decode.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_personality(const uint8_t *buf, size_t len,
				      enum remappr_personality *out);

/**
 * Decode the node-bus role_flags byte of the optional TBL_PERSONALITY table
 * (§N4b) into @p role_flags_out. An absent table, or a producer that omits the
 * byte (append-only forward-compat), yields 0 (VALID clear = "unset", so the
 * caller keeps the compile-time CONFIG_REMAPPR_NODE_BUS_MAIN default). The byte
 * is passed through verbatim; interpret it with REMAPPR_CFG_ROLE_VALID /
 * REMAPPR_CFG_ROLE_COORD. @return REMAPPR_CONFIG_OK, or REMAPPR_CONFIG_ERR_TABLE_VER
 * for an unsupported table version.
 */
int remappr_config_decode_role(const uint8_t *buf, size_t len,
			       uint8_t *role_flags_out);

/**
 * Decode the node-bus fwd_mode byte of the optional TBL_PERSONALITY table (§N4c
 * mode-A) into @p fwd_mode_out. An absent table, or a producer that omits the
 * byte (append-only forward-compat), yields REMAPPR_FWD_MODE_RESOLVED (mode B),
 * so every pre-§N4c blob keeps today's resolved-HID forwarding. The byte is
 * passed through verbatim (an unrecognized mode the node cannot honor is left to
 * the caller to reject). @return REMAPPR_CONFIG_OK, or REMAPPR_CONFIG_ERR_TABLE_VER
 * for an unsupported table version.
 */
int remappr_config_decode_fwd_mode(const uint8_t *buf, size_t len,
				   uint8_t *fwd_mode_out);

/**
 * Decode the cluster_mode byte of the optional TBL_PERSONALITY table (§5.4) into
 * @p cluster_mode_out. An absent table or a producer that omits the byte yields
 * REMAPPR_CLUSTER_MODE_AUTO (every older blob carries 0 there). Passed through
 * verbatim. @return REMAPPR_CONFIG_OK, or REMAPPR_CONFIG_ERR_TABLE_VER.
 */
int remappr_config_decode_cluster_mode(const uint8_t *buf, size_t len,
				       uint8_t *cluster_mode_out);

/**
 * Decode the cluster_power byte of the optional TBL_PERSONALITY table (§5.8) into
 * @p cluster_power_out. Absent table or byte: REMAPPR_CLUSTER_POWER_AUTO. Passed
 * through verbatim. @return REMAPPR_CONFIG_OK, or REMAPPR_CONFIG_ERR_TABLE_VER.
 */
int remappr_config_decode_cluster_power(const uint8_t *buf, size_t len,
					uint8_t *cluster_power_out);

/**
 * Check that a validated blob is meant for this device: its TBL_PERSONALITY
 * byte 0 must equal @p want. Images that own their config through the
 * device-config service gate every slot and every staged blob on it, so a
 * keyboard config pushed to a dongle is refused instead of half-applied.
 *
 * @return REMAPPR_CONFIG_OK on a match; REMAPPR_CONFIG_ERR_MISSING when the blob
 *         declares no personality; REMAPPR_CONFIG_ERR_DEVICE when it declares a
 *         different one; REMAPPR_CONFIG_ERR_TABLE_VER / _TABLE_FRAME on a
 *         malformed table.
 */
int remappr_config_check_personality(const uint8_t *buf, size_t len,
				     enum remappr_personality want);

/* ---- dongle settings decode (device-config plan, step 1) ----------------- */

/*
 * TBL_DONGLE v1 wire layout (little-endian), 16 bytes. Settings of a 2.4 GHz
 * dongle. Every field is optional: a bit in `set` says the config sets it, a
 * clear bit keeps the image default (its Kconfig value), so a config may carry
 * only the fields the user changed. An absent table sets nothing.
 *
 *   u16 set                   ; REMAPPR_DONGLE_SET_* bitmask (unknown bits ignored)
 *   u8  flags                 ; bit0 NKRO (route keystrokes out NKRO, else boot 6KRO)
 *   u8  hid_submit_timeout_ms ; wait for a busy USB report buffer, 0..50
 *   u32 pair_window_ms        ; pairing window length, 5000..600000
 *   u16 pair_done_replay_ms   ; PAIR_DONE replay grace after a bond, 0..30000
 *   u16 failsafe_ms           ; silent node -> all-keys-up after, 50..2000
 *   u16 roster_live_ms        ; silent node -> listed offline after, 100..60000
 *   u16 _reserved             ; 0
 *
 * Deliberately NOT here: auto-pair (bench-only, it defeats the pair-button
 * trust-on-first-use) and the TDMA timing / channel seed (the dongle and every
 * node must agree on them, so they stay build-time). Bytes past 16 are skipped
 * so a later version may append fields.
 */
#define REMAPPR_DONGLE_TBL_LEN 16U

#define REMAPPR_DONGLE_SET_NKRO             (1U << 0)
#define REMAPPR_DONGLE_SET_PAIR_WINDOW      (1U << 1)
#define REMAPPR_DONGLE_SET_PAIR_DONE_REPLAY (1U << 2)
#define REMAPPR_DONGLE_SET_FAILSAFE         (1U << 3)
#define REMAPPR_DONGLE_SET_ROSTER_LIVE      (1U << 4)
#define REMAPPR_DONGLE_SET_HID_SUBMIT       (1U << 5)

#define REMAPPR_DONGLE_FLAG_NKRO 0x01U

/* Accepted ranges (the decoder rejects a set field outside them). */
#define REMAPPR_DONGLE_PAIR_WINDOW_MIN_MS      5000U
#define REMAPPR_DONGLE_PAIR_WINDOW_MAX_MS      600000U
#define REMAPPR_DONGLE_PAIR_DONE_REPLAY_MAX_MS 30000U
#define REMAPPR_DONGLE_FAILSAFE_MIN_MS         50U
#define REMAPPR_DONGLE_FAILSAFE_MAX_MS         2000U
#define REMAPPR_DONGLE_ROSTER_LIVE_MIN_MS      100U
#define REMAPPR_DONGLE_ROSTER_LIVE_MAX_MS      60000U
#define REMAPPR_DONGLE_HID_SUBMIT_MAX_MS       50U

/** Decoded TBL_DONGLE. Only the fields whose REMAPPR_DONGLE_SET_* bit is in
 *  @ref set are meaningful; the rest are zero. */
struct remappr_dongle_settings {
	uint16_t set;
	bool     nkro;
	uint8_t  hid_submit_timeout_ms;
	uint32_t pair_window_ms;
	uint16_t pair_done_replay_ms;
	uint16_t failsafe_ms;
	uint16_t roster_live_ms;
};

/**
 * Decode the optional TBL_DONGLE of a validated blob into @p out. An absent
 * table zeroes @p out (set == 0) and returns OK. A set field outside its range,
 * or a roster-live horizon shorter than the failsafe when both are set, is
 * rejected with REMAPPR_CONFIG_ERR_BOUNDS.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_dongle(const uint8_t *buf, size_t len,
				 struct remappr_dongle_settings *out);

/* ---- radio settings decode (device-config plan, step 2) ----------------- */

/*
 * TBL_RADIO v1 wire layout: the 8-byte form in include/remappr/radio_settings.h
 * (set mask, auto-pair flag, input repeats, keepalive ms, beacon loss ms). The
 * settings of a node's own 2.4 GHz link; any node with a radio reads it. On a
 * split build the main MCU forwards them to the radio coprocessor
 * (SET_RADIO_CONFIG). Bytes past 8 are skipped so a later version may append.
 */

/**
 * Decode the optional TBL_RADIO of a validated blob into @p out. An absent
 * table zeroes @p out (set == 0, all build defaults) and returns OK. A set
 * field outside its range is rejected with REMAPPR_CONFIG_ERR_BOUNDS.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_radio(const uint8_t *buf, size_t len,
				struct remappr_radio_settings *out);

/* ---- update settings decode (firmware update plan, phase 2) -------------- */

/*
 * TBL_UPDATE v1 wire layout (little-endian), append-only like TBL_RADIO:
 *   u8 set (REMAPPR_UPDATE_SET_*) | u16 confirm_s | u8 checks | u8 route
 * A field whose set bit is clear keeps its default. confirm_s is the window a
 * new image has to pass its checks in (5..600 s); checks is a bitmask of
 * REMAPPR_UPDATE_CHECK_*; route is the update route the keymap's bootloader
 * action enters (0xFF: the first one software can enter). Bytes past 5 are
 * skipped so a later version may append.
 */
#define REMAPPR_UPDATE_SETTINGS_LEN_V1 5U

#define REMAPPR_UPDATE_SET_CONFIRM_S (1U << 0)
#define REMAPPR_UPDATE_SET_CHECKS    (1U << 1)
#define REMAPPR_UPDATE_SET_ROUTE     (1U << 2)

#define REMAPPR_UPDATE_CHECK_USB (1U << 0) /* USB configured by a host */
#define REMAPPR_UPDATE_CHECK_APP (1U << 1) /* the host sent FW_CONFIRM */
#define REMAPPR_UPDATE_CHECKS_ALL (REMAPPR_UPDATE_CHECK_USB | REMAPPR_UPDATE_CHECK_APP)

#define REMAPPR_UPDATE_CONFIRM_S_MIN 5U
#define REMAPPR_UPDATE_CONFIRM_S_MAX 600U
#define REMAPPR_UPDATE_ROUTE_DEFAULT 0xFFU

struct remappr_update_settings {
	uint8_t set; /* REMAPPR_UPDATE_SET_*: which fields the config gives */
	uint16_t confirm_s;
	uint8_t checks;
	uint8_t route;
};

/**
 * Decode the optional TBL_UPDATE of a validated blob into @p out. An absent
 * table zeroes @p out (set == 0, every field its default) and returns OK. A set
 * field out of range is REMAPPR_CONFIG_ERR_BOUNDS; whether the board has the
 * route is the reader's check (remappr/bootloader.h).
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_update(const uint8_t *buf, size_t len,
				 struct remappr_update_settings *out);

/* ---- power settings decode (sleep-wake design) --------------------------- */

struct remappr_power_settings;

/*
 * TBL_POWER v1 wire layout: the 16-byte form in lib/power/include/remappr/power.h (set
 * mask, idle / sleep / off timeouts in ms, 0 = never). Any personality reads
 * it; on external power nothing sleeps whatever it says.
 */

/**
 * Decode the optional TBL_POWER of a validated blob into @p out. An absent
 * table zeroes @p out (set == 0, all build defaults) and returns OK. A set
 * field outside its range is rejected with REMAPPR_CONFIG_ERR_BOUNDS.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_power(const uint8_t *buf, size_t len,
				struct remappr_power_settings *out);

/* ---- display screens decode (display part design §3) -------------------- */

struct remappr_screen_view;
struct remappr_screen_page;
struct remappr_screen_widget;

/**
 * Find and check the optional TBL_DISPLAY (layout in include/remappr/screen.h)
 * of a validated blob, and point @p v into it. Checked: the version, the
 * framing, the counts against REMAPPR_SCREEN_*_MAX, every page's widget run,
 * every widget's kind, font, size and pool range. Which part a page names is
 * the screen service's to check (it knows the parts). An absent table gives
 * page_count 0 and OK.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_display_view(const uint8_t *buf, size_t len, struct remappr_screen_view *v);

/** Page @p i of a view (i < page_count). */
void remappr_screen_view_page(const struct remappr_screen_view *v, uint8_t i,
			      struct remappr_screen_page *out);

/** Widget @p i of a view (i < widget_count). */
void remappr_screen_view_widget(const struct remappr_screen_view *v, uint8_t i,
				struct remappr_screen_widget *out);

/* ---- slider bindings (slider part design §4b) ---------------------------- */

/*
 * TBL_SLIDER v1 wire layout (little-endian): what each slider does, per layer.
 * Decoded with the keymap (remappr_config_decode_keymap -> keymap.sliders),
 * since STEPS name BEHAVIOR-table indices like TBL_ENCODER.
 *
 *   u16 count
 *   repeat count (REMAPPR_SLIDER_TBL_ENTRY_LEN = 10 bytes each):
 *     u8  slider    ; rank among the SLIDER parts (0 = first)
 *     u8  layer     ; 0xFF = any layer without its own entry
 *     u8  kind      ; 1 LEVEL, 2 STEPS (enum remappr_slider_kind)
 *     u8  arg       ; LEVEL: target (enum remappr_slider_target);
 *                   ; STEPS: steps across the travel, 1..100
 *     u8  min       ; LEVEL: output at the bottom; STEPS: 0
 *     u8  max       ; LEVEL: output at the top (min > max = reversed); STEPS: 0
 *     u16 up_bh     ; STEPS: BEHAVIOR index per step up (0xFFFF none); LEVEL: 0xFFFF
 *     u16 down_bh   ; STEPS: BEHAVIOR index per step down (0xFFFF none); LEVEL: 0xFFFF
 *
 * The decoder refuses an unknown kind or target, a step count outside 1..100,
 * a non-zero reserved field and a behavior index out of range. Whether a
 * `slider` names a part that exists is the slider service's check
 * (remappr_config_sliders_check, with the image's SLIDER part count).
 */

/**
 * Is every TBL_SLIDER entry's slider below @p slider_count (the image's SLIDER
 * parts)? An absent table passes. Framing is the keymap decoder's to refuse;
 * here a short table is ERR_TABLE_FRAME too.
 *
 * @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_REFERENCE or a framing error.
 */
int remappr_config_sliders_check(const uint8_t *buf, size_t len, uint8_t slider_count);

/**
 * Is every TBL_ENCODER entry's encoder_index below @p encoder_count (the
 * encoders the image can bind)? An absent table passes; 0 refuses any entry.
 * A table shorter than its count is ERR_TABLE_FRAME. The keymap decoder of an
 * image built without encoder bindings (CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS=n)
 * refuses through this with 0, and so does the one without slider bindings
 * through remappr_config_sliders_check().
 *
 * @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_REFERENCE or a framing error.
 */
int remappr_config_encoders_check(const uint8_t *buf, size_t len, uint16_t encoder_count);

/* ---- joystick decode (input-layout plan §4) ----------------------------- */

/*
 * TBL_JOYSTICK v1 wire layout (little-endian): what a config makes of the
 * joystick's analog inputs and its hat. Calibration (raw min, centre, max)
 * belongs to the unit and is never in a config.
 *
 *   u8  hat_ways        ; 4 or 8 (0 = 8)
 *   u8  axis_count      ; entries that follow, 0..REMAPPR_JOY_INPUTS_MAX
 *   repeat axis_count (REMAPPR_JOYSTICK_TBL_AXIS_LEN bytes each):
 *     u8  input         ; analog input 0..5, each listed at most once
 *     u8  out_axis      ; report axis 0..5 (X Y Z Rx Ry Rz), 0xFF = off
 *     u8  flags         ; REMAPPR_JOY_AXIS_FLAG_*; unknown bits ignored
 *     u8  curve         ; enum remappr_joy_curve
 *     u8  inner_pct     ; centre deadzone
 *     u8  outer_pct     ; edge band read as full; inner + outer < 100
 *     u16 reserved      ; 0
 *
 * An input with no entry keeps the default (same axis, linear, no deadzone).
 * Bytes past the entries are skipped so a later version may append.
 *
 * v2 (docs/protocols/part-wire-v1.md §4): what an input MEANS only; its shaping (invert,
 * radial, curve, deadzones) is the AXES part's, in TBL_PART:
 *
 *   u8  hat_ways
 *   u8  axis_count
 *   repeat axis_count (REMAPPR_JOYSTICK_TBL_AXIS_LEN_V2 bytes each):
 *     u8  input
 *     u8  out_axis
 *
 * A v1 table is still read for one release; its shaping then counts as the
 * AXES part's lowest config layer (remappr_part_legacy_set).
 */
#define REMAPPR_JOYSTICK_TBL_HDR_LEN     2U
#define REMAPPR_JOYSTICK_TBL_AXIS_LEN    8U
#define REMAPPR_JOYSTICK_TBL_AXIS_LEN_V2 2U

/** Decoded TBL_JOYSTICK: one config per analog input (by input index). */
/* axis_set below is one bit per input. */
_Static_assert(REMAPPR_JOY_INPUTS_MAX <= 8U, "axis_set holds one bit per joystick input");

struct remappr_joystick_config {
	uint8_t version;    /* the table's version, 0 when absent         */
	uint8_t hat_ways;   /* REMAPPR_JOY_HAT_4WAY or _8WAY             */
	uint8_t axis_set;   /* bit i: the table configured input i        */
	struct remappr_joy_axis_cfg axis[REMAPPR_JOY_INPUTS_MAX];
};

/**
 * Decode the optional TBL_JOYSTICK of a validated blob into @p out. An absent
 * table yields an 8-way hat and every input on its default. A hat_ways other
 * than 0/4/8, more than six entries, an input past the sixth or listed twice,
 * or an entry outside its range (remappr_joy_axis_cfg_ok) is rejected with
 * REMAPPR_CONFIG_ERR_BOUNDS.
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_joystick(const uint8_t *buf, size_t len,
				   struct remappr_joystick_config *out);

/* ---- part settings decode (docs/protocols/part-wire-v1.md §2) ---------------------------- */

/*
 * TBL_PART (id 29, was TBL_SENSOR) wire layout (little-endian): settings for
 * the device's parts, by registry id (<dt-bindings/remappr/sensor.h>).
 *
 *   u16 count           ; entries that follow (v1: u8 count + u8 reserved 0,
 *                       ; the same bytes for count < 256)
 *   repeat count (REMAPPR_SENSOR_TBL_ENTRY_LEN bytes each):
 *     u8  part          ; index among the device's parts
 *     u8  id            ; REMAPPR_SENSOR_<setting>
 *     u8  ch            ; channel (v1: reserved 0, so channel 0)
 *     u8  reserved      ; 0
 *     i32 value
 *
 * Table version 1 or 2: a v1 table is a v2 table whose every channel is 0, so a
 * compiler writes 1 unless an entry names another channel (firmware older than
 * the PART namespace then refuses the table and keeps its defaults).
 * A setting with no entry keeps its default (the adapter's, or the board's
 * remappr,setting-defaults). Whether a part exists, lists the setting and has
 * the channel is the part subsystem's check (remappr_part_entries_check), not
 * this decoder's. Bytes past the entries are skipped so a later version may
 * append.
 */
#define REMAPPR_SENSOR_TBL_HDR_LEN   2U
#define REMAPPR_SENSOR_TBL_ENTRY_LEN 8U

/**
 * Decode the optional TBL_PART of a validated blob into @p out (up to @p cap
 * entries), their number into *@p count. An absent table yields 0 entries.
 * More entries than @p cap, or a table shorter than its count, is rejected.
 *
 * @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_TABLE_VER,
 *         REMAPPR_CONFIG_ERR_TABLE_FRAME or REMAPPR_CONFIG_ERR_BOUNDS.
 */
int remappr_config_decode_sensor(const uint8_t *buf, size_t len,
				 struct remappr_part_entry *out, uint16_t cap,
				 uint16_t *count);

/* ---- action bindings decode (§F, Phase F) ------------------------------- */

/*
 * TBL_ACTION_BINDING v1 wire layout (little-endian): a sparse list binding key
 * positions to semantic actions, consumed by the personality output adapter
 * (subsys/remappr/personality), NOT the behavior engine. It is ADDITIVE and
 * OPTIONAL — it sits alongside the required TBL_BINDING (the direct keymap path),
 * never replacing it, so the same cell can carry both a behavior and an action.
 *
 *   u16 count           number of {position, action} records
 *   u16 num_positions   the position-space the records index into
 *   record[count]:
 *     u16 position      key position (< num_positions)
 *     u8  kind          enum remappr_action_kind
 *     u8  reserved      (= 0)
 *     u16 code          kind-dependent (see struct remappr_action)
 *     u16 arg0
 *     u16 arg1
 *
 * Like TBL_PERSONALITY, the decoder validates only structural framing/bounds and
 * passes the action fields through verbatim — an unrecognized kind is left for
 * the resolver to reject, so a config built for newer firmware degrades to
 * UNSUPPORTED instead of failing to decode. An absent table yields zero bindings.
 */
#define REMAPPR_ACTION_TBL_HDR_LEN 4U  /* u16 count + u16 num_positions      */
#define REMAPPR_ACTION_TBL_REC_LEN 10U /* u16 position + 8-byte action body  */

/** One decoded action binding: a key position and the action it emits. */
struct remappr_action_binding {
	uint16_t              position;
	struct remappr_action action;
};

/**
 * Decode the optional TBL_ACTION_BINDING table of a validated blob into the
 * caller-owned @p out array (capacity @p out_cap records). An absent table sets
 * @p out_count / @p out_num_positions to 0 and returns OK. Re-validates framing,
 * the record count against @p out_cap (ERR_BOUNDS), and each position against the
 * table's declared num_positions (ERR_REFERENCE). Action kind/code are passed
 * through verbatim for the resolver to judge (forward-compat, §19).
 *
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_config_decode_actions(const uint8_t *buf, size_t len,
				  struct remappr_action_binding *out,
				  uint16_t out_cap, uint16_t *out_count,
				  uint16_t *out_num_positions);

/* ---- store gates (audit 2026-11 E #27, #30) ------------------------------ */
// Pattern check: no GoF pattern (-) — rejected — two pure validators over the existing decoders, a plain rules struct

/**
 * The keyboard store gate's kind check: a config a keyboard can run. It must
 * declare the keyboard personality, or none (a config written before
 * TBL_PERSONALITY, or the seeded built-in keymap), and carry a keymap
 * (TBL_LAYER and TBL_BINDING). A mouse, joystick or dongle config, or one with
 * no keymap, is refused instead of becoming active and failing to decode on
 * every boot.
 *
 * @return REMAPPR_CONFIG_OK; REMAPPR_CONFIG_ERR_DEVICE for another declared
 *         personality; REMAPPR_CONFIG_ERR_MISSING with no keymap;
 *         REMAPPR_CONFIG_ERR_TABLE_VER / _TABLE_FRAME on a malformed
 *         TBL_PERSONALITY.
 */
int remappr_config_check_keyboard(const uint8_t *buf, size_t len);

/**
 * The geometry gate for a keyboard config a cluster coordinator syncs (§5.5): a
 * member of @p positions keys takes it only when
 *   - the keymap has exactly @p positions; or
 *   - the config's TBL_CLUSTER v2 side map has a side of that many keys and the
 *     keymap holds the whole map; or
 *   - it has no side map and the parent it came from declares the same key count
 *     (@p parent_positions, 0 = not known): the same-image split the derived
 *     side map stands for (§5.3), whatever the size of its keymap.
 * Any side of the right size will do: a half may not have settled on its own
 * side yet, and a refusal is latched.
 *
 * @return REMAPPR_CONFIG_OK; REMAPPR_CONFIG_ERR_BOUNDS for another geometry;
 *         REMAPPR_CONFIG_ERR_MISSING / _TABLE_FRAME for a bad TBL_LAYER.
 */
int remappr_config_check_geometry(const uint8_t *buf, size_t len, uint16_t positions,
				  uint16_t parent_positions);

/**
 * The &peripheral gate (audit 2026-11 E #34): every REMAPPR_BH_PERIPHERAL record
 * in TBL_BEHAVIOR and TBL_SUBS must name a kind (its `tap`, enum
 * remappr_peripheral_kind) in @p kinds, a bitmask with bit k set for each kind
 * the image drives. A config that binds a key to a peripheral with no driver is
 * refused, instead of the key silently doing nothing.
 *
 * @return REMAPPR_CONFIG_OK; REMAPPR_CONFIG_ERR_CAPABILITY for a kind outside
 *         @p kinds; REMAPPR_CONFIG_ERR_TABLE_FRAME for a table whose records
 *         run past its frame.
 */
int remappr_config_check_peripherals(const uint8_t *buf, size_t len, uint32_t kinds);

/**
 * The same gate for any behavior whose `tap` is a verb: every record of @p type
 * (enum remappr_behavior_type: REMAPPR_BH_SYSTEM, REMAPPR_BH_OUTPUT, ...) in
 * TBL_BEHAVIOR and TBL_SUBS must name a verb in @p verbs (bit = verb).
 *
 * @return as remappr_config_check_peripherals().
 */
int remappr_config_check_verbs(const uint8_t *buf, size_t len, uint8_t type, uint32_t verbs);

/**
 * The behavior gate (lib/behavior/Kconfig): a config may use only the behaviors
 * and families this image built (REMAPPR_BH_BUILT_*, REMAPPR_BEHAVIOR_HAS_*),
 * and only behaviors whose host outputs (manifest `requires`) the image counts
 * (CONFIG_REMAPPR_BEHAVIOR_OUTPUT_*). The keyboard
 * runs it on a host's new config only. A stored or cluster-synced config skips
 * it and still decodes: remappr_config_decode_keymap() skips a built-out
 * family's tables, and the engine does nothing for its records. Every family
 * is built in an image without the behavior engine, where this accepts any
 * config.
 *
 * @return REMAPPR_CONFIG_OK; REMAPPR_CONFIG_ERR_CAPABILITY for a TBL_BEHAVIOR
 *         or TBL_SUBS record of a built-out type, or of one that needs an
 *         output the image does not count;
 *         REMAPPR_CONFIG_ERR_REFERENCE for a built-out family's table
 *         (TBL_POSHOLD, _COMBO, _MACRO, _LEADER, _CONDITIONAL, _KEY_OVERRIDE)
 *         with entries (absent or empty is accepted);
 *         REMAPPR_CONFIG_ERR_TABLE_FRAME for a table shorter than its count.
 */
int remappr_config_check_families(const uint8_t *buf, size_t len);

/**
 * A host's new config may CALL only what this image plays: every
 * REMAPPR_MACRO_CALL step in TBL_MACRO names a macro of the table, the calls
 * form no cycle and no macro nests more than REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH
 * calls (A calling B is 1; 0 refuses any call). The keyboard runs it on a
 * host's new config only; a stored one still decodes and the player skips a
 * call it cannot make.
 *
 * @param nested scratch, one byte per macro
 * @param cap    bytes at @p nested
 * @return REMAPPR_CONFIG_OK (also with no TBL_MACRO);
 *         REMAPPR_CONFIG_ERR_REFERENCE for a call past the last macro, a
 *         cycle, too deep a chain, or any call at depth 0;
 *         REMAPPR_CONFIG_ERR_BOUNDS for more macros than @p cap;
 *         REMAPPR_CONFIG_ERR_TABLE_FRAME for a table shorter than its counts.
 */
int remappr_config_check_macro_calls(const uint8_t *buf, size_t len, uint8_t *nested,
				     uint16_t cap);

/** Shared tables an image reads (struct remappr_config_shared_rules::tables). */
#define REMAPPR_SHARED_TBL_RADIO   (1U << 0) /* TBL_RADIO                */
#define REMAPPR_SHARED_TBL_MOUSE   (1U << 1) /* TBL_MOUSE                */
#define REMAPPR_SHARED_TBL_ACTIONS (1U << 2) /* TBL_ACTION_BINDING       */

/** Largest accel curve remappr_config_check_shared() holds while it checks. */
#define REMAPPR_SHARED_ACCEL_POINTS_MAX 16U

/**
 * What one image reads of the tables more than one image reads. Every image
 * that reads a shared table runs the same check on it (the decoder's own
 * framing and range rules, then the image's pool sizes below), so a table one
 * image refuses is not silently dropped by another. A table the image does not
 * read (its bit clear) is not checked: it is not that image's to refuse.
 */
struct remappr_config_shared_rules {
	uint8_t  tables;           /**< REMAPPR_SHARED_TBL_* the image reads     */
	uint8_t  accel_points;     /**< TBL_MOUSE accel points it holds          */
	uint16_t action_cap;       /**< TBL_ACTION_BINDING records it holds      */
	uint16_t action_positions; /**< positions a binding may name (0 = any)   */
};

/**
 * Check the shared tables of a validated blob against @p rules.
 *
 * @return REMAPPR_CONFIG_OK (an absent table passes), or the first failing
 *         table's negative remappr_config_result; REMAPPR_CONFIG_ERR_BOUNDS
 *         for more accel points or bindings than the image holds, or a binding
 *         past @p rules->action_positions; REMAPPR_CONFIG_ERR_CAPABILITY when
 *         @p rules asks for a check this build has not
 *         (CONFIG_REMAPPR_CONFIG_CHECK_* off), whatever the blob holds.
 */
int remappr_config_check_shared(const uint8_t *buf, size_t len,
				const struct remappr_config_shared_rules *rules);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONFIG_BLOB_H_ */
