/*
 * Keymap-DSL parser suite (lib/keymap_parse): the placement cursor walk
 * (§6), action -> engine-cell mapping (§5.2) and composite pool layout (§5.5).
 *
 * These are the algorithms extracted from app/keyboard_node so they can be
 * unit-tested without a board; the devicetree token arrays the app feeds in are
 * reproduced here as plain literals (app.overlay adds the behavior-helper nodes
 * for test_dt_helpers_and_mpause).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/keymap_parse.h>
#include <remappr/behavior_table.h>
#include <dt-bindings/remappr/layout.h>
#include <dt-bindings/remappr/behavior.h>
#include <dt-bindings/remappr/keys.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

/* ---- Physical layout (§6) ------------------------------------------------ */

ZTEST(keymap_parse, test_layout_autogrid)
{
	/* Three KEY()s, columns = 3: one row at x = 0, 100, 200 (1/100 u). */
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0},
	};
	struct remappr_key_geom g[3];
	struct remappr_layout_grid grid = {.columns = 3};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].x, 0);
	zassert_equal(g[0].y, 0);
	zassert_equal(g[1].x, 100);
	zassert_equal(g[1].y, 0);
	zassert_equal(g[2].x, 200);
	zassert_equal(g[2].y, 0);

	/* Defaults: 1.0u size, no rotation, pivot at the key centre. */
	zassert_equal(g[0].w, 100);
	zassert_equal(g[0].h, 100);
	zassert_equal(g[0].rotation, 0);
	zassert_equal(g[0].rotx, 50);
	zassert_equal(g[0].roty, 50);
	zassert_equal(g[1].rotx, 150);
}

ZTEST(keymap_parse, test_layout_place_loose)
{
	/* Two placed keys (row 0) and two loose ones: the loose keys go in one
	 * row a quarter unit under the board, left to right, 1.0u each. */
	struct remappr_key_geom g[4] = {
		{.x = 0, .y = 0, .w = 100, .h = 100, .rotx = 50, .roty = 50},
		{.x = 100, .y = 0, .w = 200, .h = 150, .rotx = 200, .roty = 75},
	};

	remappr_layout_place_loose(g, ARRAY_SIZE(g));

	zassert_equal(g[1].w, 200, "placed keys untouched");
	zassert_equal(g[2].x, 0);
	zassert_equal(g[2].y, 175);
	zassert_equal(g[3].x, 100);
	zassert_equal(g[3].y, 175);
	zassert_equal(g[3].w, 100);
	zassert_equal(g[3].rotx, 150);
	zassert_equal(g[3].roty, 225);
}

ZTEST(keymap_parse, test_layout_place_loose_rotated_and_empty)
{
	/* A key turned 45 degrees about its centre reaches below its rect: the
	 * loose row clears it. With nothing placed the row starts at 0,0. */
	struct remappr_key_geom g[2] = {
		{.x = 0, .y = 0, .w = 100, .h = 100, .rotation = 4500,
		 .rotx = 50, .roty = 50},
	};

	remappr_layout_place_loose(g, ARRAY_SIZE(g));
	zassert_true(g[1].y >= 100 + 25 + 20, "under the turned corner");

	struct remappr_key_geom none[2] = {0};

	remappr_layout_place_loose(none, ARRAY_SIZE(none));
	zassert_equal(none[0].y, 0);
	zassert_equal(none[1].x, 100);
}

ZTEST(keymap_parse, test_layout_column_wrap)
{
	/* columns = 2, three keys: the third wraps to row 1. */
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0},
	};
	struct remappr_key_geom g[3];
	struct remappr_layout_grid grid = {.columns = 2};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].x, 0);
	zassert_equal(g[0].y, 0);
	zassert_equal(g[1].x, 100);
	zassert_equal(g[1].y, 0);
	zassert_equal(g[2].x, 0);
	zassert_equal(g[2].y, 100);
}

ZTEST(keymap_parse, test_layout_gap)
{
	/* columns = 3, KEY GAP KEY: the second key lands at column 2. */
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_SKIP, 0}, {REMAPPR_PLACE_AT, 0},
	};
	struct remappr_key_geom g[2];
	struct remappr_layout_grid grid = {.columns = 3};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].x, 0);
	zassert_equal(g[1].x, 200);
	zassert_equal(g[1].y, 0);
}

ZTEST(keymap_parse, test_layout_per_row_widths)
{
	/* rows = {1, 2}: row 0 holds one key, row 1 holds two. */
	static const uint16_t rows[] = {1, 2};
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0},
	};
	struct remappr_key_geom g[3];
	struct remappr_layout_grid grid = {
		.columns = 99, .rows = rows, .nrows = ARRAY_SIZE(rows),
	};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].x, 0);
	zassert_equal(g[0].y, 0);
	zassert_equal(g[1].x, 0);
	zassert_equal(g[1].y, 100);
	zassert_equal(g[2].x, 100);
	zassert_equal(g[2].y, 100);
}

ZTEST(keymap_parse, test_layout_explicit_overrides)
{
	/* One key with explicit position, size, rotation and pivot. */
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0},   {REMAPPR_PLACE_X, 5},
		{REMAPPR_PLACE_Y, 2},    {REMAPPR_PLACE_W, 2},
		{REMAPPR_PLACE_H, 3},    {REMAPPR_PLACE_ROT, 90},
		{REMAPPR_PLACE_ROTX, 7}, {REMAPPR_PLACE_ROTY, 8},
	};
	struct remappr_key_geom g[1];
	struct remappr_layout_grid grid = {.columns = 10};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].x, 500);
	zassert_equal(g[0].y, 200);
	zassert_equal(g[0].w, 200);
	zassert_equal(g[0].h, 300);
	zassert_equal(g[0].rotation, 9000);
	zassert_equal(g[0].rotx, 700);
	zassert_equal(g[0].roty, 800);
}

ZTEST(keymap_parse, test_layout_pivot_default_with_size)
{
	/* A 2x2u key at the origin: pivot defaults to the centre (100, 100). */
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_W, 2}, {REMAPPR_PLACE_H, 2},
	};
	struct remappr_key_geom g[1];
	struct remappr_layout_grid grid = {.columns = 10};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].w, 200);
	zassert_equal(g[0].h, 200);
	zassert_equal(g[0].rotx, 100);
	zassert_equal(g[0].roty, 100);
}

ZTEST(keymap_parse, test_layout_npos_guard)
{
	/* Three KEY()s but only room for two: the third &at is ignored, no
	 * overflow past out[npos). */
	struct remappr_place_tok toks[] = {
		{REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0}, {REMAPPR_PLACE_AT, 0},
	};
	struct remappr_key_geom g[2];
	struct remappr_layout_grid grid = {.columns = 5};

	remappr_layout_build(toks, ARRAY_SIZE(toks), &grid, g, ARRAY_SIZE(g));

	zassert_equal(g[0].x, 0);
	zassert_equal(g[1].x, 100);
}

/* ---- Action mapping (§5.2) ----------------------------------------------- */

ZTEST(keymap_parse, test_map_key_family)
{
	/* KEY / KEY_TOGGLE / SYSTEM / LEADER carry their usage in tap. */
	const uint8_t types[] = {REMAPPR_BH_KEY, REMAPPR_BH_KEY_TOGGLE,
				 REMAPPR_BH_SYSTEM, REMAPPR_BH_LEADER};

	for (size_t i = 0; i < ARRAY_SIZE(types); i++) {
		struct remappr_act_tok t = {.type = types[i], .p0 = RK_A};
		struct remappr_behavior b = remappr_map_action(&t);

		zassert_equal(b.type, types[i]);
		zassert_equal(b.tap, RK_A, "type %u", types[i]);
		zassert_equal(b.hold, 0);
	}
}

ZTEST(keymap_parse, test_map_layer_family)
{
	/* MOMENTARY / TO / TOGGLE_LAYER / STICKY_LAYER carry a layer in hold. */
	const uint8_t types[] = {REMAPPR_BH_MOMENTARY, REMAPPR_BH_TO,
				 REMAPPR_BH_TOGGLE_LAYER, REMAPPR_BH_STICKY_LAYER};

	for (size_t i = 0; i < ARRAY_SIZE(types); i++) {
		struct remappr_act_tok t = {.type = types[i], .p0 = 3};
		struct remappr_behavior b = remappr_map_action(&t);

		zassert_equal(b.hold, 3, "type %u", types[i]);
		zassert_equal(b.tap, 0);
	}
}

ZTEST(keymap_parse, test_map_sticky_mod)
{
	/* A modifier USAGE is converted to its mask bit... */
	struct remappr_act_tok t = {.type = REMAPPR_BH_STICKY_MOD, .p0 = RK_LSHIFT};

	zassert_equal(remappr_map_action(&t).hold, REMAPPR_MOD_LSHIFT);

	/* ...a prebuilt mask (not a single 0xE0..0xE7 usage) passes through. */
	struct remappr_act_tok t2 = {.type = REMAPPR_BH_STICKY_MOD,
				     .p0 = REMAPPR_MOD_LCTRL | REMAPPR_MOD_LGUI};

	zassert_equal(remappr_map_action(&t2).hold, 0x09);
}

ZTEST(keymap_parse, test_map_mod_tap)
{
	/* MOD_TAP / AUTO_SHIFT: hold = mod bit of p0, tap = p1 usage. */
	struct remappr_act_tok t = {.type = REMAPPR_BH_MOD_TAP,
				    .p0 = RK_LCTRL, .p1 = RK_A};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.hold, REMAPPR_MOD_LCTRL);
	zassert_equal(b.tap, RK_A);
}

ZTEST(keymap_parse, test_map_layer_tap)
{
	/* LAYER_TAP: hold = layer index (raw, not mod-converted), tap = usage. */
	struct remappr_act_tok t = {.type = REMAPPR_BH_LAYER_TAP,
				    .p0 = 2, .p1 = RK_SPACE};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.hold, 2);
	zassert_equal(b.tap, RK_SPACE);
}

ZTEST(keymap_parse, test_map_tuning_passthrough)
{
	/* Tap-hold tuning (§5.6) copies onto the cell verbatim. */
	struct remappr_act_tok t = {.type = REMAPPR_BH_MOD_TAP,
				    .p0 = RK_LSHIFT, .p1 = RK_J,
				    .term_ms = 180, .quick_tap_ms = 120,
				    .prior_idle_ms = 90, .flavor = 2};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.tapping_term_ms, 180);
	zassert_equal(b.quick_tap_ms, 120);
	zassert_equal(b.require_prior_idle_ms, 90);
	zassert_equal(b.flavor, 2);
}

/* ---- Composites (§5.5) --------------------------------------------------- */

ZTEST(keymap_parse, test_is_composite)
{
	zassert_true(remappr_is_composite(REMAPPR_BH_TAP_DANCE));
	zassert_true(remappr_is_composite(REMAPPR_BH_MOD_MORPH));
	zassert_true(remappr_is_composite(REMAPPR_BH_MACRO));
	zassert_false(remappr_is_composite(REMAPPR_BH_KEY));
	zassert_false(remappr_is_composite(REMAPPR_BH_MOD_TAP));
	zassert_false(remappr_is_composite(REMAPPR_BH_TRANS));
}

ZTEST(keymap_parse, test_build_and_fill_composites)
{
	static const struct remappr_act_tok dance[] = {
		{.type = REMAPPR_BH_KEY, .p0 = RK_A},
		{.type = REMAPPR_BH_KEY, .p0 = RK_B},
	};
	static const struct remappr_act_tok morph[] = {
		{.type = REMAPPR_BH_KEY, .p0 = RK_COMMA},     /* normal  */
		{.type = REMAPPR_BH_KEY, .p0 = RK_SEMICOLON}, /* swapped */
	};
	static const uint16_t mac_usages[] = {RK_X, RK_Y, RK_Z};

	struct remappr_comp_def defs[] = {
		{.ord = 10, .type = REMAPPR_BH_TAP_DANCE, .subs = dance, .nsubs = 2},
		{.ord = 11, .type = REMAPPR_BH_MOD_MORPH, .mods = RK_LALT,
		 .subs = morph, .nsubs = 2},
		{.ord = 12, .type = REMAPPR_BH_MACRO, .musages = mac_usages,
		 .nmusages = 3},
	};

	struct remappr_behavior subs[8];
	struct remappr_macro macros[2];
	struct remappr_macro_step steps[8];
	struct remappr_comp_res res[3];
	uint16_t nsubs = 0xFFFF, nmac = 0xFFFF;
	struct remappr_comp_pools pools = {
		.subs = subs, .subs_cap = ARRAY_SIZE(subs),
		.macros = macros, .macros_cap = ARRAY_SIZE(macros),
		.steps = steps, .steps_cap = ARRAY_SIZE(steps),
	};

	remappr_build_composites(defs, ARRAY_SIZE(defs), &pools, res, &nsubs, &nmac);

	/* tap-dance (2) + mod-morph (2) -> 4 subs; one macro. */
	zassert_equal(nsubs, 4);
	zassert_equal(nmac, 1);

	/* tap-dance at sub offset 0; steps mapped through remappr_map_action. */
	zassert_equal(res[0].ord, 10);
	zassert_equal(res[0].sub_index, 0);
	zassert_equal(res[0].sub_count, 2);
	zassert_equal(subs[0].type, REMAPPR_BH_KEY);
	zassert_equal(subs[0].tap, RK_A);
	zassert_equal(subs[1].tap, RK_B);

	/* mod-morph packed right after, at sub offset 2. */
	zassert_equal(res[1].ord, 11);
	zassert_equal(res[1].sub_index, 2);
	zassert_equal(res[1].sub_count, 2);
	zassert_equal(subs[2].tap, RK_COMMA);
	zassert_equal(subs[3].tap, RK_SEMICOLON);

	/* macro at index 0, three TAP steps. */
	zassert_equal(res[2].ord, 12);
	zassert_equal(res[2].macro_index, 0);
	zassert_equal(macros[0].num_steps, 3);
	zassert_equal(macros[0].steps, &steps[0]);
	zassert_equal(steps[0].op, REMAPPR_MACRO_TAP);
	zassert_equal(steps[0].arg, RK_X);
	zassert_equal(steps[2].arg, RK_Z);

	/* fill_composite patches a referencing layer cell. */
	struct remappr_behavior dcell = {.type = REMAPPR_BH_TAP_DANCE};

	remappr_fill_composite(&dcell, 10, res, ARRAY_SIZE(res));
	zassert_equal(dcell.sub_index, 0);
	zassert_equal(dcell.sub_count, 2);

	struct remappr_behavior mcell = {.type = REMAPPR_BH_MOD_MORPH};

	remappr_fill_composite(&mcell, 11, res, ARRAY_SIZE(res));
	zassert_equal(mcell.sub_index, 2);
	zassert_equal(mcell.sub_count, 2);
	zassert_equal(mcell.hold, REMAPPR_MOD_LALT); /* RK_LALT usage -> bit */

	struct remappr_behavior xcell = {.type = REMAPPR_BH_MACRO};

	remappr_fill_composite(&xcell, 12, res, ARRAY_SIZE(res));
	zassert_equal(xcell.tap, 0); /* macro index */

	/* An unknown ord leaves the cell untouched. */
	struct remappr_behavior ucell = {.type = REMAPPR_BH_TAP_DANCE,
					 .sub_index = 0xAB};

	remappr_fill_composite(&ucell, 999, res, ARRAY_SIZE(res));
	zassert_equal(ucell.sub_index, 0xAB);
}

ZTEST(keymap_parse, test_build_macro_ops)
{
	/* Per-step ops (§5.5): press Ctrl, tap C, release Ctrl, wait 30 ms. */
	static const uint16_t usages[] = {RK_LCTRL, RK_C, RK_LCTRL, 30};
	static const uint8_t ops[] = {REMAPPR_MACRO_PRESS, REMAPPR_MACRO_TAP,
				      REMAPPR_MACRO_RELEASE, REMAPPR_MACRO_WAIT};
	struct remappr_comp_def defs[] = {
		{.ord = 5, .type = REMAPPR_BH_MACRO, .musages = usages,
		 .nmusages = 4, .mops = ops},
	};
	struct remappr_behavior subs[1];
	struct remappr_macro macros[1];
	struct remappr_macro_step steps[4];
	struct remappr_comp_res res[1];
	struct remappr_comp_pools pools = {
		.subs = subs, .subs_cap = ARRAY_SIZE(subs),
		.macros = macros, .macros_cap = ARRAY_SIZE(macros),
		.steps = steps, .steps_cap = ARRAY_SIZE(steps),
	};

	remappr_build_composites(defs, ARRAY_SIZE(defs), &pools, res, NULL, NULL);

	zassert_equal(macros[0].num_steps, 4);
	zassert_equal(steps[0].op, REMAPPR_MACRO_PRESS);
	zassert_equal(steps[0].arg, RK_LCTRL);
	zassert_equal(steps[1].op, REMAPPR_MACRO_TAP);
	zassert_equal(steps[1].arg, RK_C);
	zassert_equal(steps[2].op, REMAPPR_MACRO_RELEASE);
	zassert_equal(steps[3].op, REMAPPR_MACRO_WAIT);
	zassert_equal(steps[3].arg, 30);

	/* mops == NULL keeps the legacy all-TAP behavior. */
	struct remappr_comp_def legacy[] = {
		{.ord = 6, .type = REMAPPR_BH_MACRO, .musages = usages,
		 .nmusages = 2, .mops = NULL},
	};
	struct remappr_behavior lsubs[1];
	struct remappr_macro lmac[1];
	struct remappr_macro_step lsteps[2];
	struct remappr_comp_res lres[1];
	struct remappr_comp_pools lpools = {
		.subs = lsubs, .subs_cap = ARRAY_SIZE(lsubs),
		.macros = lmac, .macros_cap = ARRAY_SIZE(lmac),
		.steps = lsteps, .steps_cap = ARRAY_SIZE(lsteps),
	};

	remappr_build_composites(legacy, ARRAY_SIZE(legacy), &lpools, lres, NULL,
				 NULL);
	zassert_equal(lsteps[0].op, REMAPPR_MACRO_TAP);
	zassert_equal(lsteps[1].op, REMAPPR_MACRO_TAP);
}

/* The app.overlay nodes, written with the behavior helpers, lowered by the
 * same step macros app kb_engine.c uses. */
#define T_MACRO DT_NODELABEL(macro_hold)
#define T_MUSAGE REMAPPR_DT_MACRO_STEP_ARG
#define T_MOP REMAPPR_DT_MACRO_STEP_OP

ZTEST(keymap_parse, test_dt_helpers_and_mpause)
{
	/* Each helper made a node of its compatible with the given values. */
	zassert_true(DT_NODE_HAS_COMPAT(T_MACRO, remappr_macro));
	zassert_equal(DT_PROP(T_MACRO, bh_type), RBH_MACRO);
	zassert_true(DT_NODE_HAS_COMPAT(DT_NODELABEL(type_ok), remappr_type));
	zassert_str_equal(DT_PROP(DT_NODELABEL(type_ok), text), "ok");
	zassert_equal(DT_PROP(DT_NODELABEL(multitap_ab), term_ms), 180);
	zassert_equal(DT_PROP_LEN(DT_NODELABEL(multitap_ab), steps), 2);
	zassert_equal(DT_PROP(DT_NODELABEL(modswap_dot), mods), RK_LSHIFT);
	zassert_equal(DT_PROP(DT_NODELABEL(modswap_dot), bh_type), RBH_MOD_MORPH);

	/* &mpause is a 0-cell step: op PAUSE_FOR_RELEASE, arg defaults to 0. */
	static const uint16_t usages[] = {DT_FOREACH_PROP_ELEM(T_MACRO, steps, T_MUSAGE)};
	static const uint8_t ops[] = {DT_FOREACH_PROP_ELEM(T_MACRO, steps, T_MOP)};
	struct remappr_comp_def defs[] = {
		{.ord = DT_DEP_ORD(T_MACRO), .type = REMAPPR_BH_MACRO,
		 .musages = usages, .nmusages = ARRAY_SIZE(usages), .mops = ops},
	};
	struct remappr_behavior subs[1];
	struct remappr_macro macros[1];
	struct remappr_macro_step steps[4];
	struct remappr_comp_res res[1];
	struct remappr_comp_pools pools = {
		.subs = subs, .subs_cap = ARRAY_SIZE(subs),
		.macros = macros, .macros_cap = ARRAY_SIZE(macros),
		.steps = steps, .steps_cap = ARRAY_SIZE(steps),
	};

	remappr_build_composites(defs, ARRAY_SIZE(defs), &pools, res, NULL, NULL);

	zassert_equal(macros[0].num_steps, 4);
	zassert_equal(steps[0].op, REMAPPR_MACRO_PRESS);
	zassert_equal(steps[0].arg, RK_LSHIFT);
	zassert_equal(steps[1].op, REMAPPR_MACRO_PAUSE_FOR_RELEASE);
	zassert_equal(steps[1].arg, 0);
	zassert_equal(steps[2].op, REMAPPR_MACRO_RELEASE);
	zassert_equal(steps[2].arg, RK_LSHIFT);
	zassert_equal(steps[3].op, REMAPPR_MACRO_TAP);
	zassert_equal(steps[3].arg, RK_C);
}

ZTEST(keymap_parse, test_nested_composites)
{
	/* A tap-dance whose 2nd step is a macro (nested §5.5): 1 tap = A,
	 * 2 taps = the macro. The macro is defined AFTER the dance in defs[] to
	 * prove pass 2 is order-independent. */
	static const struct remappr_act_tok dance[] = {
		{.type = REMAPPR_BH_KEY, .p0 = RK_A},
		{.type = REMAPPR_BH_MACRO, .ref_ord = 77}, /* -> the macro below */
	};
	static const uint16_t mac_usages[] = {RK_H, RK_I};
	struct remappr_comp_def defs[] = {
		{.ord = 10, .type = REMAPPR_BH_TAP_DANCE, .subs = dance, .nsubs = 2},
		{.ord = 77, .type = REMAPPR_BH_MACRO, .musages = mac_usages,
		 .nmusages = 2},
	};
	struct remappr_behavior subs[2];
	struct remappr_macro macros[1];
	struct remappr_macro_step steps[2];
	struct remappr_comp_res res[2];
	struct remappr_comp_pools pools = {
		.subs = subs, .subs_cap = ARRAY_SIZE(subs),
		.macros = macros, .macros_cap = ARRAY_SIZE(macros),
		.steps = steps, .steps_cap = ARRAY_SIZE(steps),
	};

	remappr_build_composites(defs, ARRAY_SIZE(defs), &pools, res, NULL, NULL);

	/* sub[0] = plain key A; sub[1] = the nested macro, link patched to index 0
	 * by pass 2 even though the macro is the later def. */
	zassert_equal(subs[0].type, REMAPPR_BH_KEY);
	zassert_equal(subs[0].tap, RK_A);
	zassert_equal(subs[1].type, REMAPPR_BH_MACRO);
	zassert_equal(subs[1].tap, 0); /* macro_index of ord 77 */
}

#if REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0
ZTEST(keymap_parse, test_dt_call_step_patched_to_macro_index)
{
	/* macro_outer = tap A, <&macro_hold>, <&type_ok>: the two calls lower to
	 * CALL with the target's ord, and pass 2 patches in its macro index
	 * (outer is placed first, so the targets' indices are not yet known). */
#define T_OUTER DT_NODELABEL(macro_outer)
	static const uint16_t outer_args[] = {DT_FOREACH_PROP_ELEM(T_OUTER, steps, T_MUSAGE)};
	static const uint8_t outer_ops[] = {DT_FOREACH_PROP_ELEM(T_OUTER, steps, T_MOP)};
	static const uint16_t hold_args[] = {DT_FOREACH_PROP_ELEM(T_MACRO, steps, T_MUSAGE)};
	static const uint8_t hold_ops[] = {DT_FOREACH_PROP_ELEM(T_MACRO, steps, T_MOP)};

	zassert_equal(outer_ops[1], REMAPPR_MACRO_CALL);
	zassert_equal(outer_args[1], DT_DEP_ORD(T_MACRO));
	zassert_equal(outer_ops[2], REMAPPR_MACRO_CALL);
	zassert_equal(outer_args[2], DT_DEP_ORD(DT_NODELABEL(type_ok)));

	struct remappr_comp_def defs[] = {
		{.ord = DT_DEP_ORD(T_OUTER), .type = REMAPPR_BH_MACRO,
		 .musages = outer_args, .nmusages = ARRAY_SIZE(outer_args), .mops = outer_ops},
		{.ord = DT_DEP_ORD(T_MACRO), .type = REMAPPR_BH_MACRO,
		 .musages = hold_args, .nmusages = ARRAY_SIZE(hold_args), .mops = hold_ops},
		{.ord = DT_DEP_ORD(DT_NODELABEL(type_ok)), .type = REMAPPR_BH_MACRO,
		 .text = DT_PROP(DT_NODELABEL(type_ok), text)},
		{.ord = 999, .type = REMAPPR_BH_MACRO, .musages = (const uint16_t[]){998},
		 .nmusages = 1, .mops = (const uint8_t[]){REMAPPR_MACRO_CALL}},
	};
	struct remappr_behavior subs[1];
	struct remappr_macro macros[4];
	struct remappr_macro_step steps[16];
	struct remappr_comp_res res[ARRAY_SIZE(defs)];
	struct remappr_comp_pools pools = {
		.subs = subs, .subs_cap = ARRAY_SIZE(subs),
		.macros = macros, .macros_cap = ARRAY_SIZE(macros),
		.steps = steps, .steps_cap = ARRAY_SIZE(steps),
	};

	remappr_build_composites(defs, ARRAY_SIZE(defs), &pools, res, NULL, NULL);

	zassert_equal(macros[0].steps[0].op, REMAPPR_MACRO_TAP);
	zassert_equal(macros[0].steps[1].op, REMAPPR_MACRO_CALL);
	zassert_equal(macros[0].steps[1].arg, 1, "macro_hold is macro 1");
	zassert_equal(macros[0].steps[2].arg, 2, "type_ok is macro 2");
	zassert_equal(macros[3].steps[0].arg, UINT16_MAX, "an unknown target is skipped");
#undef T_OUTER
}
#endif

/* ---- Pointer / lighting / output / positional-hold (§5.2-F/G/H, §28) ----- */

ZTEST(keymap_parse, test_map_output)
{
	/* &output: tap = route/verb, hold = profile (0 when action-1). */
	struct remappr_act_tok t = {.type = REMAPPR_BH_OUTPUT,
				    .p0 = REMAPPR_OUT_BLE, .p1 = 2};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.type, REMAPPR_BH_OUTPUT);
	zassert_equal(b.tap, REMAPPR_OUT_BLE);
	zassert_equal(b.hold, 2);
}

ZTEST(keymap_parse, test_map_mouse)
{
	/* &mouse: tap = op, hold = button/direction code. */
	struct remappr_act_tok t = {.type = REMAPPR_BH_MOUSE,
				    .p0 = REMAPPR_MOUSE_MOVE,
				    .p1 = REMAPPR_MDIR_LEFT};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.tap, REMAPPR_MOUSE_MOVE);
	zassert_equal(b.hold, REMAPPR_MDIR_LEFT);
}

ZTEST(keymap_parse, test_map_lighting)
{
	/* &light: action/target in tap/hold; hue/sat/val pack into the fields the
	 * engine reads back as the lighting event, overriding any tuning slots. */
	struct remappr_act_tok t = {.type = REMAPPR_BH_LIGHTING,
				    .p0 = REMAPPR_LIGHT_COLOR,
				    .p1 = REMAPPR_LIGHT_PER_KEY,
				    .hue = 200, .sat = 255, .val = 128,
				    .term_ms = 999 /* must be overridden by hue */};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.tap, REMAPPR_LIGHT_COLOR);
	zassert_equal(b.hold, REMAPPR_LIGHT_PER_KEY);
	zassert_equal(b.tapping_term_ms, 200);       /* hue (not term_ms 999) */
	zassert_equal(b.quick_tap_ms, 255);          /* sat */
	zassert_equal(b.require_prior_idle_ms, 128); /* val */
}

ZTEST(keymap_parse, test_map_positional_hold)
{
	/* Positional-hold (§28): the trigger list borrows the caller's storage and
	 * rides onto the cell verbatim; the engine reads it on tap-hold types. */
	static const uint16_t trig[] = {3, 7, 11};
	struct remappr_act_tok t = {.type = REMAPPR_BH_MOD_TAP,
				    .p0 = RK_LSHIFT, .p1 = RK_A,
				    .trigger_positions = trig,
				    .num_trigger_positions = 3};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.num_trigger_positions, 3);
	zassert_equal_ptr(b.trigger_positions, trig);
	zassert_equal(b.trigger_positions[1], 7);

	/* Absent list => NULL / 0 (every key counts). */
	struct remappr_act_tok plain = {.type = REMAPPR_BH_MOD_TAP,
					.p0 = RK_LSHIFT, .p1 = RK_A};
	struct remappr_behavior pb = remappr_map_action(&plain);

	zassert_is_null(pb.trigger_positions);
	zassert_equal(pb.num_trigger_positions, 0);
}

/* ---- Granular sugar verbs (§5.2-F/G/I) ----------------------------------- */

ZTEST(keymap_parse, test_map_mouse_granular)
{
	/* &mousebtn / &mousemove / &mousescroll lower to &mouse with the op fixed
	 * and the single param as the button / direction. */
	struct remappr_act_tok btn = {.type = RBH_MOUSE_BTN,
				      .p0 = REMAPPR_MBTN_RIGHT};
	struct remappr_behavior b = remappr_map_action(&btn);

	zassert_equal(b.type, REMAPPR_BH_MOUSE);
	zassert_equal(b.tap, REMAPPR_MOUSE_KEY);
	zassert_equal(b.hold, REMAPPR_MBTN_RIGHT);

	struct remappr_act_tok mv = {.type = RBH_MOUSE_MOVE, .p0 = REMAPPR_MDIR_UP};

	b = remappr_map_action(&mv);
	zassert_equal(b.type, REMAPPR_BH_MOUSE);
	zassert_equal(b.tap, REMAPPR_MOUSE_MOVE);
	zassert_equal(b.hold, REMAPPR_MDIR_UP);

	struct remappr_act_tok sc = {.type = RBH_MOUSE_SCROLL,
				     .p0 = REMAPPR_MDIR_DOWN};

	b = remappr_map_action(&sc);
	zassert_equal(b.type, REMAPPR_BH_MOUSE);
	zassert_equal(b.tap, REMAPPR_MOUSE_SCROLL);
	zassert_equal(b.hold, REMAPPR_MDIR_DOWN);
}

ZTEST(keymap_parse, test_map_lighting_sugar)
{
	/* &backlight / &ledmatrix lower to &light with the target fixed; the action
	 * rides in tap, and hue/sat/val still pack through for a COLOR instance. */
	struct remappr_act_tok bl = {.type = RBH_BACKLIGHT,
				     .p0 = REMAPPR_LIGHT_BRI_UP};
	struct remappr_behavior b = remappr_map_action(&bl);

	zassert_equal(b.type, REMAPPR_BH_LIGHTING);
	zassert_equal(b.tap, REMAPPR_LIGHT_BRI_UP);
	zassert_equal(b.hold, REMAPPR_LIGHT_BACKLIGHT);

	struct remappr_act_tok lm = {.type = RBH_LEDMATRIX,
				     .p0 = REMAPPR_LIGHT_COLOR,
				     .hue = 120, .sat = 200, .val = 64};

	b = remappr_map_action(&lm);
	zassert_equal(b.type, REMAPPR_BH_LIGHTING);
	zassert_equal(b.tap, REMAPPR_LIGHT_COLOR);
	zassert_equal(b.hold, REMAPPR_LIGHT_PER_KEY);
	zassert_equal(b.tapping_term_ms, 120);       /* hue packs through */
	zassert_equal(b.quick_tap_ms, 200);          /* sat */
	zassert_equal(b.require_prior_idle_ms, 64);  /* val */

	struct remappr_act_tok ind = {.type = RBH_INDICATOR,
				      .p0 = REMAPPR_LIGHT_ON};

	b = remappr_map_action(&ind);
	zassert_equal(b.type, REMAPPR_BH_LIGHTING);
	zassert_equal(b.tap, REMAPPR_LIGHT_ON);
	zassert_equal(b.hold, REMAPPR_LIGHT_INDICATOR);
}

ZTEST(keymap_parse, test_map_softoff)
{
	/* &softoff lowers to &system SOFT_OFF (no param). */
	struct remappr_act_tok t = {.type = RBH_SOFTOFF};
	struct remappr_behavior b = remappr_map_action(&t);

	zassert_equal(b.type, REMAPPR_BH_SYSTEM);
	zassert_equal(b.tap, REMAPPR_SYS_SOFT_OFF);
}

ZTEST(keymap_parse, test_map_system_sugar)
{
	/* The §5.2-I device verbs lower to &system with a fixed action. */
	const struct {
		uint8_t  rbh;
		uint16_t sys;
	} cases[] = {
		{RBH_EXTPOWER, REMAPPR_SYS_EXT_POWER_TOGGLE},
		{RBH_CLEARSTORAGE, REMAPPR_SYS_CLEAR_STORAGE},
		{RBH_DEBUG, REMAPPR_SYS_DEBUG_TOGGLE},
		{RBH_NKRO, REMAPPR_SYS_NKRO_TOGGLE},
		{RBH_SWAPKEYS, REMAPPR_SYS_SWAP_KEYS},
		{RBH_UNPAIR, REMAPPR_SYS_UNPAIR},
		{RBH_PEERPAIR, REMAPPR_SYS_PEER_PAIR},
		{RBH_FACTORYRESET, REMAPPR_SYS_FACTORY_RESET},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		struct remappr_act_tok t = {.type = cases[i].rbh};
		struct remappr_behavior b = remappr_map_action(&t);

		zassert_equal(b.type, REMAPPR_BH_SYSTEM, "case %zu", i);
		zassert_equal(b.tap, cases[i].sys, "case %zu", i);
	}
}

ZTEST(keymap_parse, test_map_locks_and_tune)
{
	/* &guilock / &secure carry the lock action in tap; &tunetapterm the term. */
	struct remappr_act_tok gl = {.type = REMAPPR_BH_GUI_LOCK,
				     .p0 = REMAPPR_LOCK_TOGGLE};
	struct remappr_act_tok sc = {.type = REMAPPR_BH_SECURE,
				     .p0 = REMAPPR_LOCK_ON};
	struct remappr_act_tok tt = {.type = REMAPPR_BH_TUNE_TERM, .p0 = 175};

	zassert_equal(remappr_map_action(&gl).tap, REMAPPR_LOCK_TOGGLE);
	zassert_equal(remappr_map_action(&sc).tap, REMAPPR_LOCK_ON);
	zassert_equal(remappr_map_action(&tt).tap, 175);
}

/* ---- Text / type + unicode / autocorrect (§5.2-D/-E) --------------------- */

ZTEST(keymap_parse, test_char_to_usage)
{
	bool shift;

	zassert_equal(remappr_char_to_usage('a', &shift), 0x04);
	zassert_false(shift);
	zassert_equal(remappr_char_to_usage('z', &shift), 0x1D);
	zassert_equal(remappr_char_to_usage('A', &shift), 0x04);
	zassert_true(shift, "uppercase needs Shift");
	zassert_equal(remappr_char_to_usage('1', &shift), 0x1E);
	zassert_false(shift);
	zassert_equal(remappr_char_to_usage('!', &shift), 0x1E);
	zassert_true(shift, "! is Shift+1");
	zassert_equal(remappr_char_to_usage(' ', &shift), 0x2C);
	zassert_equal(remappr_char_to_usage('\x01', &shift), 0, "unmappable -> 0");
}

ZTEST(keymap_parse, test_string_to_steps)
{
	struct remappr_macro_step steps[16];
	/* "Hi!" => Shift PRESS, H, Shift RELEASE, i, Shift PRESS, !, Shift RELEASE. */
	size_t n = remappr_string_to_steps("Hi!", steps, ARRAY_SIZE(steps));

	zassert_equal(n, 7, "shift runs are batched");
	zassert_equal(steps[0].op, REMAPPR_MACRO_PRESS);
	zassert_equal(steps[0].arg, 0xE1); /* LSHIFT */
	zassert_equal(steps[1].op, REMAPPR_MACRO_TAP);
	zassert_equal(steps[1].arg, 0x0B); /* H = 0x04 + 7 */
	zassert_equal(steps[2].op, REMAPPR_MACRO_RELEASE);
	zassert_equal(steps[3].arg, 0x0C); /* i = 0x04 + 8 */
	zassert_equal(steps[5].arg, 0x1E); /* ! = Shift+1 */
	zassert_equal(steps[6].op, REMAPPR_MACRO_RELEASE);
}

ZTEST(keymap_parse, test_build_type_macro)
{
	/* A &type composite (text != NULL) expands into a macro of TAP steps. */
	struct remappr_comp_def defs[] = {
		{.ord = 20, .type = REMAPPR_BH_MACRO, .text = "ab"},
	};
	struct remappr_behavior subs[1];
	struct remappr_macro macros[1];
	struct remappr_macro_step steps[8];
	struct remappr_comp_res res[1];
	uint16_t nmac = 0;
	struct remappr_comp_pools pools = {
		.subs = subs, .subs_cap = ARRAY_SIZE(subs),
		.macros = macros, .macros_cap = ARRAY_SIZE(macros),
		.steps = steps, .steps_cap = ARRAY_SIZE(steps),
	};

	remappr_build_composites(defs, ARRAY_SIZE(defs), &pools, res, NULL, &nmac);

	zassert_equal(nmac, 1, "one macro built from the type string");
	zassert_equal(res[0].macro_index, 0);
	zassert_equal(macros[0].num_steps, 2, "\"ab\" -> 2 TAP steps");
	zassert_equal(steps[0].op, REMAPPR_MACRO_TAP);
	zassert_equal(steps[0].arg, 0x04); /* a */
	zassert_equal(steps[1].arg, 0x05); /* b */
}

ZTEST(keymap_parse, test_map_unicode_autocorrect)
{
	struct remappr_act_tok u = {.type = REMAPPR_BH_UNICODE, .p0 = 0x20AC}; /* euro */
	struct remappr_act_tok a = {.type = REMAPPR_BH_AUTOCORRECT,
				    .p0 = REMAPPR_LOCK_ON};

	zassert_equal(remappr_map_action(&u).type, REMAPPR_BH_UNICODE);
	zassert_equal(remappr_map_action(&u).tap, 0x20AC);
	zassert_equal(remappr_map_action(&a).tap, REMAPPR_LOCK_ON);
}

ZTEST(keymap_parse, test_map_pointer_macro_verbs)
{
	/* &dragscroll lowers to &mouse DRAGSCROLL; &autolayer carries a layer in
	 * hold; &recordmacro / &playmacro carry a slot in tap. */
	struct remappr_act_tok ds = {.type = RBH_DRAGSCROLL};
	struct remappr_act_tok al = {.type = REMAPPR_BH_AUTO_LAYER, .p0 = 2};
	struct remappr_act_tok rec = {.type = REMAPPR_BH_MACRO_RECORD, .p0 = 1};
	struct remappr_act_tok play = {.type = REMAPPR_BH_MACRO_PLAY, .p0 = 1};
	struct remappr_behavior b = remappr_map_action(&ds);

	zassert_equal(b.type, REMAPPR_BH_MOUSE);
	zassert_equal(b.tap, REMAPPR_MOUSE_DRAGSCROLL);
	zassert_equal(remappr_map_action(&al).hold, 2);
	zassert_equal(remappr_map_action(&rec).tap, 1);
	zassert_equal(remappr_map_action(&play).tap, 1);
}

ZTEST(keymap_parse, test_map_peripherals)
{
	/* §5.2-J verbs lower to BH_PERIPHERAL with a fixed kind; arg -> hold. */
	struct remappr_act_tok h = {.type = RBH_HAPTIC, .p0 = 3};
	struct remappr_act_tok j = {.type = RBH_JOYSTICK, .p0 = 1};
	struct remappr_act_tok w = {.type = RBH_WPM};
	struct remappr_behavior b = remappr_map_action(&h);

	zassert_equal(b.type, REMAPPR_BH_PERIPHERAL);
	zassert_equal(b.tap, REMAPPR_PERIPH_HAPTIC);
	zassert_equal(b.hold, 3);
	zassert_equal(remappr_map_action(&j).tap, REMAPPR_PERIPH_JOYSTICK);
	zassert_equal(remappr_map_action(&j).hold, 1);
	zassert_equal(remappr_map_action(&w).tap, REMAPPR_PERIPH_WPM);
}

/* Frozen output of the hand-written lowering this generated code replaced, for
 * two inputs: modifier usages (0xE1, 0xE5) and values that show truncation. */
struct lowering_row {
	uint8_t type;
	uint8_t out;
	uint16_t tap_a;
	uint16_t hold_a;
	uint16_t tap_b;
	uint16_t hold_b;
};

static const struct lowering_row lowering_golden[] = {
#include "lowering_golden.inc"
};

static const struct lowering_row *lowering_row_for(unsigned int type)
{
	for (size_t i = 0; i < ARRAY_SIZE(lowering_golden); i++) {
		if (lowering_golden[i].type == type) {
			return &lowering_golden[i];
		}
	}
	return NULL;
}

ZTEST(keymap_parse, test_lowering_matches_golden)
{
	zassert_equal(ARRAY_SIZE(lowering_golden), 66);

	for (unsigned int type = 0; type <= UINT8_MAX; type++) {
		const struct lowering_row *r = lowering_row_for(type);
		const struct lowering_row none = {.out = (uint8_t)type};
		const struct lowering_row *want = (r != NULL) ? r : &none;
		struct remappr_act_tok ta = {.type = (uint8_t)type, .p0 = 0xE1, .p1 = 0xE5};
		struct remappr_act_tok tb = {.type = (uint8_t)type, .p0 = 0x1234, .p1 = 0x55};
		struct remappr_behavior a = remappr_map_action(&ta);
		struct remappr_behavior b = remappr_map_action(&tb);

		zassert_equal(a.type, want->out, "type %u", type);
		zassert_equal(a.tap, want->tap_a, "type %u", type);
		zassert_equal(a.hold, want->hold_a, "type %u", type);
		zassert_equal(b.tap, want->tap_b, "type %u", type);
		zassert_equal(b.hold, want->hold_b, "type %u", type);
		/* An alias must never survive lowering into a blob or the engine. */
		zassert_true(r == NULL || a.type < RBH_DSL_BASE, "type %u", type);
	}
}

ZTEST_SUITE(keymap_parse, NULL, NULL, NULL, NULL, NULL);
