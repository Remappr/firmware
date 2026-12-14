/*
 * The behavior-family gate (lib/behavior/Kconfig): a config may use only the
 * families the image built. Built with every family here (tests/config_blob:
 * every blob is accepted), and with all seven off in
 * tests/behavior_families_off (the check, which a host push must pass, refuses
 * each family's behavior record with ERR_CAPABILITY and each family's table
 * with entries with ERR_REFERENCE). The keymap decoder loads all of them, as a
 * stored config must: a built-out family's table is skipped and its records do
 * nothing. A core-only blob passes either way.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases, one blob per behavior family

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>

#include "blob_builder.h"

#define U_A 0x04
#define U_B 0x05
#define U_E_ACUTE 0x00E9

/* What a family's blob gets: OK where the family is built, @p off_rc where not. */
#define FAMILY_RC(has, off_rc) ((has) ? REMAPPR_CONFIG_OK : (off_rc))

static struct remappr_behavior g_behaviors[4];
static struct remappr_behavior g_cells[4];
static struct remappr_behavior g_subs[4];
static struct remappr_combo g_combos[2];
static uint16_t g_combo_pos[4];
static uint16_t g_trigger_pos[4];
static struct remappr_macro g_macros[2];
static struct remappr_macro_step g_macro_steps[4];
static struct remappr_conditional g_conditionals[2];
static uint8_t g_cond_if[4];
static struct remappr_key_override g_key_overrides[2];
static struct remappr_leader_seq g_leaders[2];
static uint8_t g_leader_usages[4];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = ARRAY_SIZE(g_behaviors),
	.cells = g_cells, .cells_cap = ARRAY_SIZE(g_cells),
	.subs = g_subs, .subs_cap = ARRAY_SIZE(g_subs),
	.combos = g_combos, .combos_cap = ARRAY_SIZE(g_combos),
	.combo_positions = g_combo_pos, .combo_positions_cap = ARRAY_SIZE(g_combo_pos),
	.trigger_positions = g_trigger_pos,
	.trigger_positions_cap = ARRAY_SIZE(g_trigger_pos),
	.macros = g_macros, .macros_cap = ARRAY_SIZE(g_macros),
	.macro_steps = g_macro_steps, .macro_steps_cap = ARRAY_SIZE(g_macro_steps),
	.conditionals = g_conditionals, .conditionals_cap = ARRAY_SIZE(g_conditionals),
	.conditional_if = g_cond_if, .conditional_if_cap = ARRAY_SIZE(g_cond_if),
	.key_overrides = g_key_overrides, .key_overrides_cap = ARRAY_SIZE(g_key_overrides),
	.leaders = g_leaders, .leaders_cap = ARRAY_SIZE(g_leaders),
	.leader_usages = g_leader_usages, .leader_usages_cap = ARRAY_SIZE(g_leader_usages),
};

static struct bb g_b;

/* 2 layers x 2 positions; behavior 0 = KEY A, behavior 1 = @p type (with its
 * sub range, @p sub_count KEY subs from 0). Cell 1 is behavior 1. */
static void keymap(uint8_t type, uint16_t tap, uint16_t hold, uint8_t sub_count)
{
	static const uint16_t binds[4] = {0, 1, 0, 0};

	bb_init(&g_b);
	bb_layer(&g_b, 2, 2, 200, 0);
	bb_behaviors_begin(&g_b, 2);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior_ex(&g_b, type, 0, 0, tap, hold, 0, 0, 0, 0, sub_count);
	bb_behaviors_end(&g_b);
	if (sub_count > 0U) {
		bb_subs_begin(&g_b, sub_count);
		for (uint8_t i = 0; i < sub_count; i++) {
			bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
		}
		bb_subs_end(&g_b);
	}
	bb_bindings(&g_b, binds, 4);
}

/* One KEY macro: a BH_MACRO record or a bare TBL_MACRO both need one. */
static void one_macro(void)
{
	bb_macros_begin(&g_b, 1);
	bb_macro_begin(&g_b, 1);
	bb_macro_step(&g_b, REMAPPR_MACRO_TAP, U_A);
	bb_macros_end(&g_b);
}

/* The push check gives @p want; the decoder loads the blob whatever it is. */
static void expect(int want, const char *what)
{
	struct remappr_keymap km;

	bb_finalize(&g_b, 2, 1, 1);
	zassert_equal(remappr_config_check_families(g_b.buf, g_b.len), want, "check: %s", what);
	zassert_equal(remappr_config_decode_keymap(g_b.buf, g_b.len, &pools, &km),
		      REMAPPR_CONFIG_OK, "decode: %s", what);
}

ZTEST(family_check, test_core_only_blob_passes)
{
	keymap(REMAPPR_BH_STICKY_MOD, 0, REMAPPR_MOD_LSHIFT, 0);
	expect(REMAPPR_CONFIG_OK, "sticky mod");
	keymap(REMAPPR_BH_CAPS_WORD, 0, 0, 0);
	expect(REMAPPR_CONFIG_OK, "caps word");
	keymap(REMAPPR_BH_KEY_REPEAT, 0, 0, 0);
	expect(REMAPPR_CONFIG_OK, "key repeat");
	/* Mod-morph and its subs are core (TBL_SUBS stays). */
	keymap(REMAPPR_BH_MOD_MORPH, 0, REMAPPR_MOD_LSHIFT, 2);
	expect(REMAPPR_CONFIG_OK, "mod-morph");
}

ZTEST(family_check, test_tap_hold_records)
{
	const int want = FAMILY_RC(REMAPPR_BEHAVIOR_HAS_TAP_HOLD, REMAPPR_CONFIG_ERR_CAPABILITY);

	keymap(REMAPPR_BH_MOD_TAP, U_A, REMAPPR_MOD_LSHIFT, 0);
	expect(want, "mod-tap");
	keymap(REMAPPR_BH_LAYER_TAP, U_A, 1, 0);
	expect(want, "layer-tap");
	keymap(REMAPPR_BH_AUTO_SHIFT, U_A, REMAPPR_MOD_LSHIFT, 0);
	expect(want, "auto-shift");
	keymap(REMAPPR_BH_LAYER_TAP_TOGGLE, 0, 1, 0);
	expect(want, "layer-tap-toggle");
	keymap(REMAPPR_BH_TUNE_TERM, 250, 0, 0);
	expect(want, "tune term");
}

ZTEST(family_check, test_sub_records_are_checked)
{
	/* A core mod-morph whose sub is a mod-tap: the SUBS record is refused. */
	bb_init(&g_b);
	bb_layer(&g_b, 2, 2, 200, 0);
	bb_behaviors_begin(&g_b, 2);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior_ex(&g_b, REMAPPR_BH_MOD_MORPH, 0, 0, 0, REMAPPR_MOD_LSHIFT, 0, 0, 0, 0, 2);
	bb_behaviors_end(&g_b);
	bb_subs_begin(&g_b, 2);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behavior(&g_b, REMAPPR_BH_MOD_TAP, 0, 0, U_A, REMAPPR_MOD_LSHIFT, 0, 0, 0);
	bb_subs_end(&g_b);
	bb_bindings(&g_b, (const uint16_t[]){0, 1, 0, 0}, 4);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_TAP_HOLD, REMAPPR_CONFIG_ERR_CAPABILITY),
	       "mod-tap sub");
}

ZTEST(family_check, test_macro_records)
{
	const int want = FAMILY_RC(REMAPPR_BEHAVIOR_HAS_MACROS, REMAPPR_CONFIG_ERR_CAPABILITY);

	keymap(REMAPPR_BH_MACRO, 0, 0, 0);
	one_macro();
	expect(want, "macro");
	keymap(REMAPPR_BH_MACRO_RECORD, 0, 0, 0);
	expect(want, "record macro");
	keymap(REMAPPR_BH_MACRO_PLAY, 0, 0, 0);
	expect(want, "play macro");
}

ZTEST(family_check, test_sequence_records)
{
	const int want = FAMILY_RC(REMAPPR_BEHAVIOR_HAS_SEQUENCES, REMAPPR_CONFIG_ERR_CAPABILITY);

	keymap(REMAPPR_BH_TAP_DANCE, 0, 0, 2);
	expect(want, "tap-dance");
	keymap(REMAPPR_BH_LEADER, 0, 0, 0);
	expect(want, "leader");
}

ZTEST(family_check, test_unicode_record)
{
	keymap(REMAPPR_BH_UNICODE, U_E_ACUTE, 0, 0);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_UNICODE, REMAPPR_CONFIG_ERR_CAPABILITY), "unicode");
}

/* A behavior whose host output the image does not count
 * (CONFIG_REMAPPR_BEHAVIOR_OUTPUT_*) is refused like a built-out one. */
#define OUTPUT_RC(output) \
	(IS_ENABLED(output) ? REMAPPR_CONFIG_OK : REMAPPR_CONFIG_ERR_CAPABILITY)

ZTEST(family_check, test_records_need_their_outputs)
{
	keymap(REMAPPR_BH_MOUSE, REMAPPR_MOUSE_KEY, 1, 0);
	expect(OUTPUT_RC(CONFIG_REMAPPR_BEHAVIOR_OUTPUT_POINTER), "mouse");
	keymap(REMAPPR_BH_AUTO_LAYER, 0, 1, 0);
	expect(OUTPUT_RC(CONFIG_REMAPPR_BEHAVIOR_OUTPUT_POINTER), "auto layer");
	keymap(REMAPPR_BH_LIGHTING, REMAPPR_LIGHT_TOGGLE, REMAPPR_LIGHT_UNDERGLOW, 0);
	expect(OUTPUT_RC(CONFIG_REMAPPR_BEHAVIOR_OUTPUT_LIGHTING), "lighting");
	keymap(REMAPPR_BH_CONSUMER, 0x00E9, 0, 0);
	expect(OUTPUT_RC(CONFIG_REMAPPR_BEHAVIOR_OUTPUT_CONSUMER), "consumer");
}

ZTEST(family_check, test_family_tables)
{
	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	bb_table_begin(&g_b, REMAPPR_TBL_POSHOLD, 1);
	bb_put16(&g_b, 1);
	bb_put16(&g_b, 0); /* behavior 0 */
	bb_put8(&g_b, 1);
	bb_put8(&g_b, 0);
	bb_put16(&g_b, 1); /* position 1 */
	bb_table_end(&g_b);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_TAP_HOLD, REMAPPR_CONFIG_ERR_REFERENCE), "poshold");

	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	bb_combos_begin(&g_b, 1);
	bb_combo(&g_b, (const uint16_t[]){0, 1}, 2, 50, REMAPPR_COMBO_ANY_LAYER, 0);
	bb_combos_end(&g_b);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_COMBOS, REMAPPR_CONFIG_ERR_REFERENCE), "combo");

	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	one_macro();
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_MACROS, REMAPPR_CONFIG_ERR_REFERENCE), "macro");

	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	bb_leaders_begin(&g_b, 1);
	bb_leader(&g_b, (const uint8_t[]){U_A}, 1, 0);
	bb_leaders_end(&g_b);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_SEQUENCES, REMAPPR_CONFIG_ERR_REFERENCE), "leader");

	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	bb_conditionals_begin(&g_b, 1);
	bb_conditional(&g_b, (const uint8_t[]){0}, 1, 1);
	bb_conditionals_end(&g_b);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_CONDITIONALS, REMAPPR_CONFIG_ERR_REFERENCE),
	       "conditional");

	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	bb_key_overrides_begin(&g_b, 1);
	bb_key_override(&g_b, U_A, REMAPPR_MOD_LSHIFT, 0, 0, U_B, 0, 0);
	bb_key_overrides_end(&g_b);
	expect(FAMILY_RC(REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES, REMAPPR_CONFIG_ERR_REFERENCE),
	       "key override");
}

ZTEST(family_check, test_empty_family_tables_pass)
{
	static const uint16_t tables[] = {
		REMAPPR_TBL_POSHOLD, REMAPPR_TBL_COMBO,       REMAPPR_TBL_MACRO,
		REMAPPR_TBL_LEADER,  REMAPPR_TBL_CONDITIONAL, REMAPPR_TBL_KEY_OVERRIDE,
	};

	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	for (size_t i = 0; i < ARRAY_SIZE(tables); i++) {
		bb_table_begin(&g_b, tables[i], 1);
		bb_put16(&g_b, 0);
		bb_table_end(&g_b);
	}
	expect(REMAPPR_CONFIG_OK, "every family table, each empty");
}

ZTEST(family_check, test_short_family_table_is_a_frame_error)
{
	keymap(REMAPPR_BH_KEY, U_B, 0, 0);
	bb_table_begin(&g_b, REMAPPR_TBL_LEADER, 1);
	bb_put8(&g_b, 1); /* one byte: no room for the u16 count */
	bb_table_end(&g_b);
	bb_finalize(&g_b, 2, 1, 1);
	if (REMAPPR_BEHAVIOR_HAS_SEQUENCES) {
		ztest_test_skip(); /* the leader decoder frames it (test_leader_decode.c) */
	}
	zassert_equal(remappr_config_check_families(g_b.buf, g_b.len),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

/* The built-in keymap encoder stores a built-out family's cell as what it does
 * (NONE), so the seeded copy passes the store gate and decodes back. */
ZTEST(family_check, test_encode_stores_a_built_out_cell_as_none)
{
	static uint8_t out[512];
	const struct remappr_behavior cells[2] = {
		{.type = REMAPPR_BH_KEY, .tap = U_A},
		{.type = REMAPPR_BH_MOD_TAP, .tap = U_A, .hold = REMAPPR_MOD_LSHIFT},
	};
	const struct remappr_keymap src = {.cells = cells, .num_layers = 1, .num_positions = 2};
	struct remappr_keymap km;
	const int n = remappr_config_encode_keymap(&src, out, sizeof(out), 1);

	zassert_true(n > 0, "encoded (%d)", n);
	zassert_equal(remappr_config_check_families(out, (size_t)n), REMAPPR_CONFIG_OK);
	zassert_equal(remappr_config_decode_keymap(out, (size_t)n, &pools, &km), REMAPPR_CONFIG_OK);
	zassert_equal(km.cells[1].type,
		      REMAPPR_BEHAVIOR_HAS_TAP_HOLD ? REMAPPR_BH_MOD_TAP : REMAPPR_BH_NONE);
}

ZTEST_SUITE(family_check, NULL, NULL, NULL, NULL, NULL);
