/*
 * Keymap ENCODE suite (remappr_config_encode_keymap): a live keymap serializes
 * back to an RMBC blob that the real decoder accepts and reproduces field-for-
 * field, and re-encoding the decoded keymap is byte-identical (stable codec).
 * Exercises every table the encoder emits: LAYER, BEHAVIOR, BINDING, SUBS,
 * MACRO, POSHOLD.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <remappr/behavior.h> /* REMAPPR_UNICODE_* */
#include <zephyr/ztest.h>

#include <string.h>

#define U_A 0x04
#define U_B 0x05
#define U_C 0x06

static const uint16_t trig[2] = {0, 1};
static const struct remappr_macro_step msteps[3] = {
	{.op = REMAPPR_MACRO_TAP, .arg = 0x000b},
	{.op = REMAPPR_MACRO_WAIT, .arg = 30},
	{.op = REMAPPR_MACRO_TAP, .arg = 0x000c},
};
static const struct remappr_macro macros_in[1] = {
	{.steps = msteps, .num_steps = 3, .flags = 0},
};
static struct remappr_behavior subs_in[2] = {
	{.type = REMAPPR_BH_KEY, .tap = 0x07},
	{.type = REMAPPR_BH_KEY, .tap = 0x08},
};
/* 2 layers × 3 positions = 6 cells, one of each interesting flavor. */
static struct remappr_behavior cells_in[6] = {
	{.type = REMAPPR_BH_KEY, .tap = U_A},
	{.type = REMAPPR_BH_MOD_TAP, .flavor = REMAPPR_TH_BALANCED, .tap = U_C,
	 .hold = REMAPPR_MOD_LSHIFT, .tapping_term_ms = 150},
	{.type = REMAPPR_BH_MOD_MORPH, .sub_index = 0, .sub_count = 2},
	{.type = REMAPPR_BH_MACRO, .tap = 0},
	{.type = REMAPPR_BH_KEY, .tap = U_B, .trigger_positions = trig,
	 .num_trigger_positions = 2},
	{.type = REMAPPR_BH_NONE},
};

static struct remappr_behavior p_behaviors[64], p_cells[64], p_subs[32];
static struct remappr_macro p_macros[16];
static struct remappr_macro_step p_msteps[64];
static uint16_t p_trig[64];

static const struct remappr_config_pools pools = {
	.behaviors = p_behaviors, .behaviors_cap = 64,
	.cells = p_cells, .cells_cap = 64,
	.subs = p_subs, .subs_cap = 32,
	.macros = p_macros, .macros_cap = 16,
	.macro_steps = p_msteps, .macro_steps_cap = 64,
	.trigger_positions = p_trig, .trigger_positions_cap = 64,
};

ZTEST(config_encode, test_roundtrip_all_tables)
{
	struct remappr_keymap km = {
		.cells = cells_in, .num_layers = 2, .num_positions = 3,
		.subs = subs_in, .num_subs = 2,
		.macros = macros_in, .num_macros = 1,
		.default_tapping_term_ms = 200, .release_debounce_ms = 5,
		.press_debounce_ms = 3,
		.matrix_press_debounce_ms = 4, .matrix_release_debounce_ms = 8,
		.caps_word_idle_ms = 2000, .sticky_release_default_ms = 1000,
		.macro_default_wait_ms = 10, .macro_default_tap_ms = 5,
		.matrix_poll_period_ms = 2,
		.mouse_move_step = 12, .mouse_scroll_step = 2,
		.unicode_mode = REMAPPR_UNICODE_MACOS,
	};
	uint8_t buf[1024];
	int n = remappr_config_encode_keymap(&km, buf, sizeof(buf), 7);

	zassert_true(n > 0, "encode failed: %d", n);

	struct remappr_blob_header h;

	zassert_equal(remappr_blob_validate(buf, n, &h), REMAPPR_CONFIG_OK);
	zassert_equal(h.config_version, 7);

	struct remappr_keymap km2;

	zassert_equal(remappr_config_decode_keymap(buf, n, &pools, &km2),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km2.num_layers, 2);
	zassert_equal(km2.num_positions, 3);
	for (int i = 0; i < 6; i++) {
		zassert_equal(km2.cells[i].type, cells_in[i].type, "cell %d type", i);
		zassert_equal(km2.cells[i].tap, cells_in[i].tap, "cell %d tap", i);
		zassert_equal(km2.cells[i].hold, cells_in[i].hold, "cell %d hold", i);
		zassert_equal(km2.cells[i].tapping_term_ms,
			      cells_in[i].tapping_term_ms);
		zassert_equal(km2.cells[i].sub_index, cells_in[i].sub_index);
		zassert_equal(km2.cells[i].sub_count, cells_in[i].sub_count);
	}

	zassert_equal(km2.num_subs, 2);
	zassert_equal(km2.subs[0].tap, 0x07);
	zassert_equal(km2.subs[1].tap, 0x08);

	/* §20 timing tail round-trips through the extended LAYER payload. */
	zassert_equal(km2.press_debounce_ms, 3);
	zassert_equal(km2.matrix_press_debounce_ms, 4);
	zassert_equal(km2.matrix_release_debounce_ms, 8);
	zassert_equal(km2.mouse_move_step, 12);
	zassert_equal(km2.mouse_scroll_step, 2);
	zassert_equal(km2.unicode_mode, REMAPPR_UNICODE_MACOS);

	zassert_equal(km2.num_macros, 1);
	zassert_equal(km2.macros[0].num_steps, 3);
	zassert_equal(km2.macros[0].steps[0].op, REMAPPR_MACRO_TAP);
	zassert_equal(km2.macros[0].steps[0].arg, 0x000b);
	zassert_equal(km2.macros[0].steps[1].op, REMAPPR_MACRO_WAIT);
	zassert_equal(km2.macros[0].steps[1].arg, 30);
	zassert_equal(km2.macros[0].steps[2].arg, 0x000c);

	zassert_equal(km2.cells[4].num_trigger_positions, 2);
	zassert_not_null(km2.cells[4].trigger_positions);
	zassert_equal(km2.cells[4].trigger_positions[0], 0);
	zassert_equal(km2.cells[4].trigger_positions[1], 1);

	/* Re-encoding the decoded keymap must be byte-identical. */
	uint8_t buf2[1024];
	int n2 = remappr_config_encode_keymap(&km2, buf2, sizeof(buf2), 7);

	zassert_equal(n2, n);
	zassert_mem_equal(buf2, buf, n, "re-encode not byte-stable");
}

/* §24 names: label the MOD_MORPH (sub_index 0) and the MACRO (macro_index 0). */
static const struct remappr_name_entry names_in[2] = {
	{.name = "swap_dot", .type = REMAPPR_BH_MOD_MORPH, .ref = 0},
	{.name = "macro_hi", .type = REMAPPR_BH_MACRO, .ref = 0},
};

ZTEST(config_encode, test_names_table)
{
	struct remappr_keymap km = {
		.cells = cells_in, .num_layers = 2, .num_positions = 3,
		.subs = subs_in, .num_subs = 2,
		.macros = macros_in, .num_macros = 1,
		.names = names_in, .num_names = 2,
		.default_tapping_term_ms = 200, .release_debounce_ms = 5,
	};
	uint8_t buf[1024];
	int n = remappr_config_encode_keymap(&km, buf, sizeof(buf), 9);

	zassert_true(n > 0, "encode failed: %d", n);

	/* The blob still decodes — the firmware decoder ignores TBL_NAMES. */
	struct remappr_keymap km2;

	zassert_equal(remappr_config_decode_keymap(buf, n, &pools, &km2),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km2.num_macros, 1);

	/* TBL_NAMES is present, v1, and well-formed per the wire layout. */
	uint16_t ver;
	const uint8_t *d;
	size_t dlen;

	zassert_true(remappr_blob_find_table(buf, n, REMAPPR_TBL_NAMES, &ver, &d,
					     &dlen),
		     "TBL_NAMES missing");
	zassert_equal(ver, 1, "names table version");

	const uint8_t *p = d;
	uint16_t count = p[0] | (p[1] << 8);

	p += 2;
	zassert_equal(count, 2, "name count");

	/* entry 0: mod-morph "swap_dot", ref 0 */
	zassert_equal(p[0], REMAPPR_NAME_KIND_MODMORPH, "entry0 kind");
	zassert_equal((uint16_t)(p[2] | (p[3] << 8)), 0, "entry0 ref");
	zassert_equal(p[4], 8, "entry0 name_len");
	zassert_mem_equal(&p[5], "swap_dot", 8, "entry0 name");
	p += 5 + p[4];

	/* entry 1: macro "macro_hi", ref 0 */
	zassert_equal(p[0], REMAPPR_NAME_KIND_MACRO, "entry1 kind");
	zassert_equal((uint16_t)(p[2] | (p[3] << 8)), 0, "entry1 ref");
	zassert_equal(p[4], 8, "entry1 name_len");
	zassert_mem_equal(&p[5], "macro_hi", 8, "entry1 name");

	/* The table payload is exactly the two entries (no trailing slack). */
	zassert_equal((size_t)((p + 5 + p[4]) - d), dlen, "names table size");
}

ZTEST(config_encode, test_no_names_table_when_empty)
{
	/* A keymap with no names emits no TBL_NAMES (forward-compat: absent ok). */
	struct remappr_keymap km = {
		.cells = cells_in, .num_layers = 2, .num_positions = 3,
		.subs = subs_in, .num_subs = 2, .macros = macros_in, .num_macros = 1,
	};
	uint8_t buf[1024];
	int n = remappr_config_encode_keymap(&km, buf, sizeof(buf), 1);
	uint16_t ver;
	const uint8_t *d;
	size_t dlen;

	zassert_true(n > 0, "encode failed: %d", n);
	zassert_false(remappr_blob_find_table(buf, n, REMAPPR_TBL_NAMES, &ver, &d,
					      &dlen),
		      "unexpected TBL_NAMES on a nameless keymap");
}

ZTEST(config_encode, test_buffer_too_small)
{
	struct remappr_keymap km = {
		.cells = cells_in, .num_layers = 2, .num_positions = 3,
		.subs = subs_in, .num_subs = 2,
		.macros = macros_in, .num_macros = 1,
	};
	uint8_t small[16];

	zassert_equal(remappr_config_encode_keymap(&km, small, sizeof(small), 1),
		      REMAPPR_CONFIG_ERR_BUDGET);
}

ZTEST(config_encode, test_empty_keymap_rejected)
{
	struct remappr_keymap km = {.cells = cells_in, .num_layers = 0,
				    .num_positions = 3};
	uint8_t buf[64];

	zassert_equal(remappr_config_encode_keymap(&km, buf, sizeof(buf), 1),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

static int check_pairs(uint16_t ver, uint16_t count, const uint8_t *pairs, size_t len)
{
	static struct bb b;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_ALT_REPEAT, ver);
	bb_put16(&b, count);
	for (size_t i = 0; i < len; i++) {
		bb_put8(&b, pairs[i]);
	}
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_check_families(b.buf, b.len);
}

ZTEST(config_encode, test_alt_repeat_push_gate)
{
#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
	uint8_t pairs[256] = {U_A, U_B};

	zassert_equal(check_pairs(1, 0, NULL, 0), REMAPPR_CONFIG_OK);
	zassert_equal(check_pairs(1, 1, pairs, 2), REMAPPR_CONFIG_OK);
	zassert_equal(check_pairs(2, 1, pairs, 2), REMAPPR_CONFIG_ERR_TABLE_VER);
	zassert_equal(check_pairs(1, 1, pairs, 1), REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_equal(check_pairs(1, 0, pairs, 2), REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_equal(check_pairs(1, 128, pairs, 256), REMAPPR_CONFIG_ERR_BOUNDS);
	pairs[1] = U_A;
	zassert_equal(check_pairs(1, 1, pairs, 2), REMAPPR_CONFIG_ERR_REFERENCE);
	pairs[1] = 0;
	zassert_equal(check_pairs(1, 1, pairs, 2), REMAPPR_CONFIG_ERR_REFERENCE);
#else
	zassert_equal(check_pairs(1, 0, NULL, 0), REMAPPR_CONFIG_ERR_CAPABILITY);
#endif
}

#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS >= 2
ZTEST(config_encode, test_alt_repeat_table)
{
	struct remappr_behavior cell = {.type = REMAPPR_BH_ALT_REPEAT};
	struct remappr_keymap km = {
		.cells = &cell, .num_layers = 1, .num_positions = 1,
		.alt_pairs = {{U_A, U_B}, {U_C, U_A}},
	};
	uint8_t buf[128];
	struct remappr_keymap decoded;

	for (int i = -1; i <= 2; i++) {
		km.custom_alt_repeat = i >= 0;
		km.num_alt_pairs = i > 0 ? i : 0;
		int n = remappr_config_encode_keymap(&km, buf, sizeof(buf), 1);

		zassert_true(n > 0);
		int rc = remappr_config_decode_keymap(buf, n, &pools, &decoded);

		if (i == 2) {
			zassert_equal(rc, REMAPPR_CONFIG_ERR_REFERENCE, "duplicate usage");
		} else {
			zassert_equal(rc, REMAPPR_CONFIG_OK);
			zassert_equal(decoded.custom_alt_repeat, km.custom_alt_repeat);
			zassert_equal(decoded.num_alt_pairs, km.num_alt_pairs);
			zassert_mem_equal(decoded.alt_pairs, km.alt_pairs, km.num_alt_pairs * 2U);
		}
	}
}
#endif

ZTEST_SUITE(config_encode, NULL, NULL, NULL, NULL, NULL);

/* A unicode mode this firmware does not know (a newer compiler's) decodes as
 * none rather than typing an unknown sequence into the host. */
ZTEST(config_encode, test_unknown_unicode_mode_reads_none)
{
	struct remappr_keymap km = {
		.cells = cells_in, .num_layers = 2, .num_positions = 3,
		.subs = subs_in, .num_subs = 2,
		.macros = macros_in, .num_macros = 1,
		.default_tapping_term_ms = 200,
		.unicode_mode = REMAPPR_UNICODE_WINCOMPOSE + 1,
	};
	uint8_t buf[1024];
	int n = remappr_config_encode_keymap(&km, buf, sizeof(buf), 1);
	struct remappr_keymap km2;

	zassert_true(n > 0, "encode failed: %d", n);
	zassert_equal(remappr_config_decode_keymap(buf, n, &pools, &km2),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km2.unicode_mode, REMAPPR_UNICODE_NONE);
}
