/*
 * Remappr config blob — keymap decoder (see lib/config_blob/include/remappr/config_blob.h).
 *
 * Expands the keymap tables of a validated blob (LAYER / BEHAVIOR / BINDING plus
 * the optional SUBS / MACRO / POSHOLD / COMBO / CONDITIONAL / KEY_OVERRIDE /
 * LEADER / ENCODER, each in its own decode_<table>.c) into the engine's
 * read-only structs (lib/behavior), re-checking every bound and cross-table
 * reference. This is the firmware "final gate" (§21): even a
 * blob the compiler swears is good is re-validated before it can drive keys.
 *
 * Table payload layouts (little-endian, table_version 1):
 *
 *   LAYER    : u16 num_layers, u16 num_positions,
 *              u16 default_tapping_term_ms, u16 release_debounce_ms
 *              [, u16 press_debounce_ms, u16 matrix_press_debounce_ms,
 *                 u16 matrix_release_debounce_ms]
 *              [, u16 caps_word_idle_ms, u16 sticky_release_default_ms,
 *                 u16 macro_default_wait_ms, u16 macro_default_tap_ms,
 *                 u16 matrix_poll_period_ms]   (v3 tail, dlen >= 24)
 *              [, u16 mouse_move_step, u16 mouse_scroll_step,
 *                 u8 unicode_mode, u8 reserved] (v4 tail, dlen >= 30;
 *                 0 = the firmware default; an unknown unicode mode
 *                 reads as 0)
 *              The optional 6-byte tail (dlen >= 14) carries the engine
 *              eager-press debounce and the matrix scan debounce pair
 *              (0 = keep the board's devicetree default). Legacy 8-byte
 *              payloads decode with all three at 0.
 *   BEHAVIOR : u16 count, then count × 16-byte record:
 *                u8 type, u8 flavor, u8 flags, u8 sub_count,
 *                u16 tap, u16 hold, u16 tapping_term_ms,
 *                u16 quick_tap_ms, u16 require_prior_idle_ms, u16 sub_index
 *   SUBS     : same framing as BEHAVIOR — sub-behaviors referenced by composite
 *              cells (mod-morph etc., §43.3). Optional. A composite record's
 *              sub_index/sub_count select subs[sub_index .. +sub_count).
 *   BINDING  : (num_layers*num_positions) × u16 behavior_index   (layer-major)
 *   COMBO    : u16 count, then per combo:
 *                u16 num_positions, u16 timeout_ms, u8 layer, u8 _pad,
 *                u16 output_behavior_index, num_positions × u16 position
 *   MACRO    : u16 count, then per macro (§43.5):
 *                v1: u16 num_steps,            num_steps × { u8 op, u8 _pad, u16 arg }
 *                v2: u16 num_steps, u8 flags, u8 _rsv,
 *                                              num_steps × { u8 op, u8 _pad, u16 arg }
 *              op = enum remappr_macro_op; arg = HID usage or delay-ms. A
 *              REMAPPR_BH_MACRO record's `tap` indexes this table. Optional. The
 *              v2 per-macro flags byte carries REMAPPR_MACRO_FLAG_PRIVATE (§17):
 *              a write-only "secret" macro whose step bytes the control read
 *              path redacts (remappr_config_redact_private_macros).
 *   POSHOLD  : u16 count, then per entry (§28):
 *                u16 behavior_index, u8 num_positions, u8 _pad,
 *                num_positions × u16 position
 *              Sets a tap-hold's positional trigger list (only an interrupt at
 *              one of these positions counts toward the hold). Optional; absent
 *              => trigger_positions stays NULL (no gating).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>
#include <remappr/behavior.h> /* REMAPPR_BEHAVIOR_POSITIONS_MAX */

#include <string.h>

#include "keymap_decode_internal.h"

#define BEHAVIOR_RECORD_LEN   16U

/*
 * Decode a BEHAVIOR-format record table (BEHAVIOR or SUBS — identical framing)
 * into @p dst (capacity @p cap). When @p required is false and the table is
 * absent, returns OK with *out_count = 0 (SUBS is optional).
 */
static int decode_record_table(const uint8_t *buf, size_t len, uint16_t table_id,
			       bool required, struct remappr_behavior *dst,
			       uint16_t cap, uint16_t *out_count,
			       const uint8_t **out_records)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*out_count = 0U;
	*out_records = NULL;

	if (!remappr_blob_find_table(buf, len, table_id, &ver, &data, &dlen)) {
		return required ? REMAPPR_CONFIG_ERR_MISSING : REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint16_t count = rd_u16(&data[0]);

	if ((uint32_t)count * BEHAVIOR_RECORD_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	*out_records = &data[2];
	for (uint16_t i = 0; dst != NULL && i < count; i++) {
		const uint8_t *r = &data[2U + (uint32_t)i * BEHAVIOR_RECORD_LEN];
		struct remappr_behavior *b = &dst[i];

		memset(b, 0, sizeof(*b));
		b->type      = r[0];
		b->flavor    = r[1];
		b->flags     = r[2];
		b->sub_count = r[3];
		b->tap                   = rd_u16(&r[4]);
		b->hold                  = rd_u16(&r[6]);
		b->tapping_term_ms       = rd_u16(&r[8]);
		b->quick_tap_ms          = rd_u16(&r[10]);
		b->require_prior_idle_ms = rd_u16(&r[12]);
		b->sub_index             = rd_u16(&r[14]);
		/* Patched in afterwards by TBL_POSHOLD (kmd_decode_poshold). */
		b->trigger_positions = NULL;
		b->num_trigger_positions = 0U;
	}

	*out_count = count;
	return REMAPPR_CONFIG_OK;
}

/* Every composite record's sub range must land inside the subs pool (§21).
 * Reads the wire records, so a check-only decode needs no pool. */
static int validate_composite_refs(const uint8_t *recs, uint16_t n, uint16_t num_subs)
{
	for (uint16_t i = 0; i < n; i++) {
		const uint8_t *r = &recs[(uint32_t)i * BEHAVIOR_RECORD_LEN];
		const uint8_t sub_count = r[3];

		if (sub_count == 0U) {
			continue;
		}
		if ((uint32_t)rd_u16(&r[14]) + sub_count > num_subs) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	return REMAPPR_CONFIG_OK;
}

#if REMAPPR_BEHAVIOR_HAS_MACROS
/* Every REMAPPR_BH_MACRO record's `tap` must index a decoded macro (§21). */
static int validate_macro_refs(const uint8_t *recs, uint16_t n, uint16_t num_macros)
{
	for (uint16_t i = 0; i < n; i++) {
		const uint8_t *r = &recs[(uint32_t)i * BEHAVIOR_RECORD_LEN];

		if (r[0] == REMAPPR_BH_MACRO && rd_u16(&r[4]) >= num_macros) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	return REMAPPR_CONFIG_OK;
}
#endif

/* The decode. @p out_km NULL = check only: @p pools carries capacities with
 * NULL backing, so every bound and reference is checked and nothing written. */
static int decode_keymap(const uint8_t *buf, size_t len,
			 const struct remappr_config_pools *pools,
			 const struct remappr_input_bounds *bounds,
			 struct remappr_keymap *out_km)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;
	int rc;

	rc = remappr_blob_validate(buf, len, NULL);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	/* A behavior family the image built out (lib/behavior/Kconfig) leaves
	 * its decoder out too: its table is skipped below, and a record of its
	 * type decodes as it is and does nothing in the engine. A host push that
	 * uses one is refused before it gets here (remappr_config_check_families),
	 * but a stored or synced config still loads. */
	/* LAYER: dimensions. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LAYER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 8U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	uint16_t num_layers = rd_u16(&data[0]);
	uint16_t num_positions = rd_u16(&data[2]);
	uint16_t default_term_ms = rd_u16(&data[4]);
	uint16_t release_debounce_ms = rd_u16(&data[6]);

	/* Optional timing tail (see the layout comment above). */
	uint16_t press_debounce_ms = 0U;
	uint16_t matrix_press_debounce_ms = 0U;
	uint16_t matrix_release_debounce_ms = 0U;

	if (dlen >= 14U) {
		press_debounce_ms = rd_u16(&data[8]);
		matrix_press_debounce_ms = rd_u16(&data[10]);
		matrix_release_debounce_ms = rd_u16(&data[12]);
	}

	/* Engine timing tail v3 (dlen >= 24): caps-word idle, sticky
	 * release-after default, macro default wait + tap, matrix poll period.
	 * An older 8/14-byte payload leaves these at 0 (today's semantics). */
	uint16_t caps_word_idle_ms = 0U;
	uint16_t sticky_release_default_ms = 0U;
	uint16_t macro_default_wait_ms = 0U;
	uint16_t macro_default_tap_ms = 0U;
	uint16_t matrix_poll_period_ms = 0U;

	if (dlen >= 24U) {
		caps_word_idle_ms = rd_u16(&data[14]);
		sticky_release_default_ms = rd_u16(&data[16]);
		macro_default_wait_ms = rd_u16(&data[18]);
		macro_default_tap_ms = rd_u16(&data[20]);
		matrix_poll_period_ms = rd_u16(&data[22]);
	}

	/* Tail v4 (dlen >= 30): mouse-key steps and the unicode input mode. */
	uint16_t mouse_move_step = 0U;
	uint16_t mouse_scroll_step = 0U;
	uint8_t unicode_mode = 0U;

	if (dlen >= 30U) {
		mouse_move_step = rd_u16(&data[24]);
		mouse_scroll_step = rd_u16(&data[26]);
		/* A newer firmware's mode would type garbage here: none instead. */
		unicode_mode = (data[28] <= REMAPPR_UNICODE_WINCOMPOSE) ? data[28] : 0U;
	}

	if (num_layers == 0U || num_positions == 0U ||
	    (bounds != NULL && (num_layers > bounds->max_layers ||
				num_positions > bounds->max_positions))) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	/* The keymap carries num_layers as a u8, and the engine tracks at most
	 * POSITIONS_MAX positions: wider would truncate the layer count, or index
	 * the engine's per-position state out of bounds. */
	if (num_layers > UINT8_MAX ||
	    num_positions > REMAPPR_BEHAVIOR_POSITIONS_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	uint32_t num_cells = (uint32_t)num_layers * num_positions;

	if (num_cells > pools->cells_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	/* BEHAVIOR: the record pool the bindings index into. */
	uint16_t num_behaviors;
	const uint8_t *behavior_recs;

	rc = decode_record_table(buf, len, REMAPPR_TBL_BEHAVIOR, true,
				 pools->behaviors, pools->behaviors_cap,
				 &num_behaviors, &behavior_recs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* SUBS: optional pool of sub-behaviors for composite cells (§43.3). */
	uint16_t num_subs;
	const uint8_t *sub_recs;

	rc = decode_record_table(buf, len, REMAPPR_TBL_SUBS, false,
				 pools->subs, pools->subs_cap, &num_subs, &sub_recs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* Composite refs (mod-morph etc.) in both pools must stay in subs[]. */
	rc = validate_composite_refs(behavior_recs, num_behaviors, num_subs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = validate_composite_refs(sub_recs, num_subs, num_subs);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* MACRO: optional pool of step lists; BH_MACRO cells index it (§43.5). */
	uint16_t num_macros;

#if REMAPPR_BEHAVIOR_HAS_MACROS
	rc = kmd_decode_macros(buf, len, pools, &num_macros);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = validate_macro_refs(behavior_recs, num_behaviors, num_macros);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = validate_macro_refs(sub_recs, num_subs, num_macros);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
#else
	num_macros = 0U; /* a BH_MACRO record does nothing in this image */
#endif

	/* POSHOLD: optional positional hold-trigger lists. Patches the BEHAVIOR
	 * records IN PLACE, so it must run before the binding copy below carries
	 * them into the cells. */
	rc = REMAPPR_BEHAVIOR_HAS_TAP_HOLD
		     ? kmd_decode_poshold(buf, len, pools, num_behaviors, num_positions)
		     : REMAPPR_CONFIG_OK;
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* BINDING: one behavior index per cell (layer-major), expanded inline. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_BINDING, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen != num_cells * 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint32_t i = 0; i < num_cells; i++) {
		uint16_t idx = rd_u16(&data[i * 2U]);

		if (idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (pools->cells != NULL) {
			pools->cells[i] = pools->behaviors[idx];
		}
	}

	/* COMBO: optional. A built-out family's table is absent or empty (the
	 * family check above), so it decodes as none. */
	uint8_t num_combos;

#if REMAPPR_BEHAVIOR_HAS_COMBOS
	rc = kmd_decode_combos(buf, len, pools, num_behaviors, num_positions,
			      bounds != NULL ? bounds->direct : NULL, &num_combos);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
#else
	num_combos = 0U;
#endif

	/* CONDITIONAL: optional tri-layers (§44.3). */
	uint8_t num_conditionals;

#if REMAPPR_BEHAVIOR_HAS_CONDITIONALS
	rc = kmd_decode_conditionals(buf, len, pools, num_layers, &num_conditionals);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
#else
	num_conditionals = 0U;
#endif

	/* KEY_OVERRIDE: optional (§43.5). */
	uint8_t num_key_overrides;

#if REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES
	rc = kmd_decode_key_overrides(buf, len, pools, num_layers,
				  &num_key_overrides);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
#else
	num_key_overrides = 0U;
#endif

	/* LEADER: optional (§43.5). */
	uint8_t num_leaders;

#if REMAPPR_BEHAVIOR_HAS_SEQUENCES
	rc = kmd_decode_leaders(buf, len, pools, num_behaviors, &num_leaders);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
#else
	num_leaders = 0U;
#endif

	/* ENCODER: optional (§4a). An image built without encoder bindings
	 * refuses a blob that binds one rather than carry the decoder. */
	uint8_t num_encoders = 0U;

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
	rc = kmd_decode_encoders(buf, len, pools, num_behaviors, &num_encoders);
#else
	rc = remappr_config_encoders_check(buf, len, 0U);
#endif
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* SLIDER: optional (slider part design §4b), refused the same way. */
	uint8_t num_sliders = 0U;

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
	rc = kmd_decode_sliders(buf, len, pools, num_behaviors, &num_sliders);
#else
	rc = remappr_config_sliders_check(buf, len, 0U);
#endif
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	if (out_km == NULL) {
		/* A host push must also fit what the engine runs: it tracks at
		 * most COMBO_MAX combos and 32 conditionals (u32 active mask) and
		 * silently ignores the rest. A stored config keeps loading. */
		if (num_combos > REMAPPR_BEHAVIOR_COMBO_MAX || num_conditionals > 32U) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
		return kmd_decode_alt_repeat(buf, len, NULL);
#else
		return REMAPPR_CONFIG_OK;
#endif
	}
	memset(out_km, 0, sizeof(*out_km));
#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
	rc = kmd_decode_alt_repeat(buf, len, out_km);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
#endif
	out_km->cells = pools->cells;
	out_km->num_layers = (uint8_t)num_layers;
	out_km->num_positions = num_positions;
	out_km->combos = num_combos > 0U ? pools->combos : NULL;
	out_km->num_combos = num_combos;
	out_km->subs = num_subs > 0U ? pools->subs : NULL;
	out_km->num_subs = num_subs;
	out_km->macros = num_macros > 0U ? pools->macros : NULL;
	out_km->num_macros = num_macros;
	out_km->conditionals =
		num_conditionals > 0U ? pools->conditionals : NULL;
	out_km->num_conditionals = num_conditionals;
	out_km->key_overrides =
		num_key_overrides > 0U ? pools->key_overrides : NULL;
	out_km->num_key_overrides = num_key_overrides;
	out_km->leaders = num_leaders > 0U ? pools->leaders : NULL;
	out_km->num_leaders = num_leaders;
	out_km->encoders = num_encoders > 0U ? pools->encoders : NULL;
	out_km->num_encoders = num_encoders;
	out_km->sliders = num_sliders > 0U ? pools->sliders : NULL;
	out_km->num_sliders = num_sliders;
	out_km->default_tapping_term_ms = default_term_ms;
	out_km->release_debounce_ms = release_debounce_ms;
	out_km->press_debounce_ms = press_debounce_ms;
	out_km->matrix_press_debounce_ms = matrix_press_debounce_ms;
	out_km->matrix_release_debounce_ms = matrix_release_debounce_ms;
	out_km->caps_word_idle_ms = caps_word_idle_ms;
	out_km->sticky_release_default_ms = sticky_release_default_ms;
	out_km->macro_default_wait_ms = macro_default_wait_ms;
	out_km->macro_default_tap_ms = macro_default_tap_ms;
	out_km->matrix_poll_period_ms = matrix_poll_period_ms;
	out_km->mouse_move_step = mouse_move_step;
	out_km->mouse_scroll_step = mouse_scroll_step;
	out_km->unicode_mode = unicode_mode;

	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_keymap(const uint8_t *buf, size_t len,
				 const struct remappr_config_pools *pools,
				 struct remappr_keymap *out_km)
{
	return decode_keymap(buf, len, pools, NULL, out_km);
}

int remappr_config_check_keymap(const uint8_t *buf, size_t len,
				const struct remappr_config_pools *pools)
{
	return remappr_config_check_input_keymap(buf, len, pools, NULL);
}

int remappr_config_check_input_keymap(const uint8_t *buf, size_t len,
				      const struct remappr_config_pools *pools,
				      const struct remappr_input_bounds *bounds)
{
	/* Same capacities, no backing: the decoders write only through these. */
	struct remappr_config_pools caps = *pools;

	caps.behaviors = NULL;
	caps.cells = NULL;
	caps.combos = NULL;
	caps.combo_positions = NULL;
	caps.trigger_positions = NULL;
	caps.subs = NULL;
	caps.macros = NULL;
	caps.macro_steps = NULL;
	caps.conditionals = NULL;
	caps.conditional_if = NULL;
	caps.key_overrides = NULL;
	caps.leaders = NULL;
	caps.leader_usages = NULL;
	caps.encoders = NULL;
	caps.sliders = NULL;
	return decode_keymap(buf, len, &caps, bounds, NULL);
}
