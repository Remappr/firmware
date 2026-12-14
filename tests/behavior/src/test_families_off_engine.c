/*
 * The engine built without any optional behavior family: each built-out
 * behavior type does nothing (like an unknown one), a built-out family's table
 * in a keymap is never read, and the core keeps working. The store gate keeps
 * such behaviors out of a pushed config (test_family_check.c); a built-in
 * keymap is the only way one still reaches the engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over plain engine presses

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_Z 0x1D

BUILD_ASSERT(!REMAPPR_BEHAVIOR_HAS_TAP_HOLD && !REMAPPR_BEHAVIOR_HAS_COMBOS &&
		     !REMAPPR_BEHAVIOR_HAS_MACROS && !REMAPPR_BEHAVIOR_HAS_SEQUENCES &&
		     !REMAPPR_BEHAVIOR_HAS_UNICODE && !REMAPPR_BEHAVIOR_HAS_CONDITIONALS &&
		     !REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES && !REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER,
	     "this suite builds every optional family out");
BUILD_ASSERT(sizeof(struct remappr_pos_state) == 24U,
	     "no retro-tap record per position without tap-hold");

static struct remappr_behavior cells[4];
static const struct remappr_macro_step steps[1] = {{.op = REMAPPR_MACRO_TAP, .arg = U_Z}};
static const struct remappr_macro macros[1] = {{.steps = steps, .num_steps = 1}};
static const uint16_t combo_keys[2] = {0, 1};
static const struct remappr_combo combos[1] = {{
	.positions = combo_keys,
	.num_positions = 2,
	.timeout_ms = 50,
	.layer = REMAPPR_COMBO_ANY_LAYER,
	.output = {.type = REMAPPR_BH_KEY, .tap = U_Z},
}};
static const uint8_t if_layers[1] = {0};
static const struct remappr_conditional conds[1] = {{
	.if_layers = if_layers, .num_if = 1, .then_layer = 1}};
static const struct remappr_key_override ovr[1] = {{.trigger = U_A, .replacement = U_Z}};
static const uint8_t leader_seq[1] = {U_A};
static const struct remappr_leader_seq leaders[1] = {{
	.usages = leader_seq, .num_usages = 1, .output = {.type = REMAPPR_BH_KEY, .tap = U_Z}}};
static struct remappr_keymap km;

/* Position 0 = KEY A, position 1 = @p cell; layer 1 maps Z everywhere (a
 * conditional pushing it would show), and every family table is filled. */
static void start(struct remappr_behavior cell)
{
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[1] = cell;
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_Z};
	cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_Z};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 2,
		.num_positions = 2,
		.default_tapping_term_ms = 200,
		.macros = macros, .num_macros = 1,
		.combos = combos, .num_combos = 1,
		.conditionals = conds, .num_conditionals = 1,
		.key_overrides = ovr, .num_key_overrides = 1,
		.leaders = leaders, .num_leaders = 1,
	};
	eng_start(&km);
}

ZTEST(families_off_engine, test_built_out_types_do_nothing)
{
	static const struct remappr_behavior built_out[] = {
		{.type = REMAPPR_BH_MOD_TAP, .tap = U_B, .hold = REMAPPR_MOD_LSHIFT},
		{.type = REMAPPR_BH_LAYER_TAP, .tap = U_B, .hold = 1},
		{.type = REMAPPR_BH_AUTO_SHIFT, .tap = U_B, .hold = REMAPPR_MOD_LSHIFT},
		{.type = REMAPPR_BH_LAYER_TAP_TOGGLE, .hold = 1},
		{.type = REMAPPR_BH_TUNE_TERM, .tap = 50},
		{.type = REMAPPR_BH_MACRO, .tap = 0},
		{.type = REMAPPR_BH_MACRO_RECORD, .tap = 0},
		{.type = REMAPPR_BH_MACRO_PLAY, .tap = 0},
		{.type = REMAPPR_BH_TAP_DANCE},
		{.type = REMAPPR_BH_LEADER},
		{.type = REMAPPR_BH_UNICODE, .tap = 0x00E9},
	};

	for (size_t i = 0; i < ARRAY_SIZE(built_out); i++) {
		start(built_out[i]);
		remappr_engine_set_unicode_mode(&g_eng, REMAPPR_UNICODE_LINUX);
		press(1, MS(0));
		release(1, MS(10));
		tick(MS(1000));
		zassert_equal(cap_count(), 0, "type %u sent a report", built_out[i].type);
		zassert_false(remappr_engine_next_deadline(&g_eng, MS(1000), NULL),
			      "type %u left something armed", built_out[i].type);
		zassert_equal(remappr_engine_unicode_mode(&g_eng), REMAPPR_UNICODE_NONE,
			      "no Unicode mode to select");
	}
}

ZTEST(families_off_engine, test_core_key_ignores_the_family_tables)
{
	start((struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B});

	/* Both combo members together: no combo, each key types itself; the
	 * key override never replaces A; the conditional never pushes layer 1. */
	press(0, MS(0));
	press(1, MS(5));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A typed");
	zassert_true(cap_has_key(cap_count() - 1, U_B), "B typed");
	zassert_false(cap_key_ever(U_Z), "no combo, override or conditional output");
	zassert_equal(remappr_engine_active_layer(&g_eng), 0);
	release(0, MS(20));
	release(1, MS(25));
	zassert_equal(cap_last()[0], 0, "all up");
}

ZTEST(families_off_engine, test_core_behaviors_still_run)
{
	/* Sticky mod (core): the next key carries it. */
	start((struct remappr_behavior){.type = REMAPPR_BH_STICKY_MOD, .hold = REMAPPR_MOD_LSHIFT});
	press(1, MS(0));
	release(1, MS(10));
	press(0, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A typed");
	zassert_equal(cap_mods(cap_count() - 1), REMAPPR_MOD_LSHIFT, "with the sticky shift");
	release(0, MS(30));
}

ZTEST_SUITE(families_off_engine, NULL, NULL, NULL, NULL, NULL);
