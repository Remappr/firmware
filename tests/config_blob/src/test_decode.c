/*
 * Keymap decode suite: BEHAVIOR/LAYER/BINDING/COMBO tables expand into engine
 * structs, and the final gate rejects out-of-range references, oversized
 * counts, missing required tables and unsupported table versions (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <remappr/behavior.h> /* POSITIONS_MAX / COMBO_KEYS bounds */
#include <zephyr/ztest.h>

#define U_A 0x04
#define U_B 0x05
#define U_C 0x06
#define U_ESC 0x29

static struct remappr_behavior g_behaviors[16];
static struct remappr_behavior g_cells[64];
static struct remappr_combo g_combos[8];
static uint16_t g_combo_pos[32];
static uint16_t g_trigger_pos[32];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 16,
	.cells = g_cells,
	.cells_cap = 64,
	.combos = g_combos,
	.combos_cap = 8,
	.combo_positions = g_combo_pos,
	.combo_positions_cap = 32,
	.trigger_positions = g_trigger_pos,
	.trigger_positions_cap = 32,
};

/*
 * 2 layers × 3 positions. Behaviors: 0=KEY A, 1=KEY B, 2=MOD_TAP(C,LSHIFT),
 * 3=ESC (combo output). Bindings layer-major.
 */
static void build_full(struct bb *b)
{
	static const uint16_t binds[6] = {
		2, 0, 1,   /* layer 0: MT, A, B   */
		0, 0, 0,   /* layer 1: A, A, A    */
	};
	static const uint16_t combo_keys[2] = {1, 2};

	bb_init(b);
	bb_layer(b, 2, 3, 200, 0);

	bb_behaviors_begin(b, 4);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOD_TAP, REMAPPR_TH_BALANCED, 0, U_C,
		    REMAPPR_MOD_LSHIFT, 180, 120, 100);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_ESC, 0, 0, 0, 0);
	bb_behaviors_end(b);

	bb_bindings(b, binds, 6);

	bb_combos_begin(b, 1);
	bb_combo(b, combo_keys, 2, 40, REMAPPR_COMBO_ANY_LAYER, 3);
	bb_combos_end(b);

	bb_finalize(b, 2, 1, 7);
}

ZTEST(blob_decode, test_decode_full)
{
	struct bb b;
	struct remappr_keymap km;

	build_full(&b);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_layers, 2);
	zassert_equal(km.num_positions, 3);

	/* layer 0, pos 0 = MOD_TAP balanced (C / shift). */
	const struct remappr_behavior *mt =
		remappr_keymap_cell(&km, 0, 0);
	zassert_equal(mt->type, REMAPPR_BH_MOD_TAP);
	zassert_equal(mt->flavor, REMAPPR_TH_BALANCED);
	zassert_equal(mt->tap, U_C);
	zassert_equal(mt->hold, REMAPPR_MOD_LSHIFT);
	zassert_equal(mt->tapping_term_ms, 180);
	zassert_equal(mt->quick_tap_ms, 120);
	zassert_equal(mt->require_prior_idle_ms, 100);
	/* No POSHOLD table => positional gating stays off (the prior default). */
	zassert_is_null(mt->trigger_positions, "trigger_positions not NULL");
	zassert_equal(mt->num_trigger_positions, 0);

	zassert_equal(remappr_keymap_cell(&km, 0, 1)->tap, U_A);
	zassert_equal(remappr_keymap_cell(&km, 0, 2)->tap, U_B);
	zassert_equal(remappr_keymap_cell(&km, 1, 0)->tap, U_A);

	/* combo: keys {1,2} -> ESC. */
	zassert_equal(km.num_combos, 1);
	zassert_equal(km.combos[0].num_positions, 2);
	zassert_equal(km.combos[0].positions[0], 1);
	zassert_equal(km.combos[0].positions[1], 2);
	zassert_equal(km.combos[0].timeout_ms, 40);
	zassert_equal(km.combos[0].output.tap, U_ESC);

	/* Legacy 8-byte LAYER payload: the optional timing tail defaults to 0. */
	zassert_equal(km.press_debounce_ms, 0);
	zassert_equal(km.matrix_press_debounce_ms, 0);
	zassert_equal(km.matrix_release_debounce_ms, 0);
}

/* Extended LAYER payload (dlen 14): the timing tail decodes (§20). */
ZTEST(blob_decode, test_decode_layer_timing_tail)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[2] = {0, 0};

	bb_init(&b);
	bb_layer_ext(&b, 1, 2, 200, 5, 3, 4, 8);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, binds, 2);
	bb_finalize(&b, 2, 1, 7);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.default_tapping_term_ms, 200);
	zassert_equal(km.release_debounce_ms, 5);
	zassert_equal(km.press_debounce_ms, 3);
	zassert_equal(km.matrix_press_debounce_ms, 4);
	zassert_equal(km.matrix_release_debounce_ms, 8);
}

ZTEST(blob_decode, test_missing_layer_table)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t idx[2] = {0, 0};

	bb_init(&b);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_MISSING);
}

ZTEST(blob_decode, test_binding_out_of_range_reference)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t idx[2] = {0, 5}; /* 5 >= num_behaviors(1) */

	bb_init(&b);
	bb_layer(&b, 1, 2, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST(blob_decode, test_binding_wrong_cell_count)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t idx[3] = {0, 0, 0}; /* declares 1x2 but gives 3 */

	bb_init(&b);
	bb_layer(&b, 1, 2, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, 3);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(blob_decode, test_cells_exceed_pool)
{
	struct bb b;
	struct remappr_keymap km;
	/* 10 layers * 10 positions = 100 cells > cells_cap (64). */
	static uint16_t idx[100];

	bb_init(&b);
	bb_layer(&b, 10, 10, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, 100);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(blob_decode, test_unsupported_table_version)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t idx[2] = {0, 0};

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_LAYER, 99); /* future version */
	bb_put16(&b, 1);
	bb_put16(&b, 2);
	bb_table_end(&b);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* Same 2×3 keymap as build_full (behavior 2 = MOD_TAP at layer-0 pos-0), plus a
 * POSHOLD entry gating behavior @p bidx on positions @p pos. */
static void build_poshold(struct bb *b, uint16_t bidx, const uint16_t *pos,
			  uint8_t npos)
{
	static const uint16_t binds[6] = {2, 0, 1, 0, 0, 0};

	bb_init(b);
	bb_layer(b, 2, 3, 200, 0);
	bb_behaviors_begin(b, 4);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOD_TAP, REMAPPR_TH_BALANCED, 0, U_C,
		    REMAPPR_MOD_LSHIFT, 180, 120, 100);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_ESC, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 6);
	bb_poshold_begin(b, 1);
	bb_poshold(b, bidx, pos, npos);
	bb_poshold_end(b);
	bb_finalize(b, 2, 1, 7);
}

ZTEST(blob_decode, test_poshold_sets_trigger_positions)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t trig[2] = {1, 2};

	build_poshold(&b, 2, trig, 2);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	/* behavior 2 (the MOD_TAP) now gates its hold on positions {1,2}, and the
	 * list survives the binding copy into the cell. */
	const struct remappr_behavior *mt = remappr_keymap_cell(&km, 0, 0);

	zassert_equal(mt->type, REMAPPR_BH_MOD_TAP);
	zassert_equal(mt->num_trigger_positions, 2);
	zassert_not_null(mt->trigger_positions, "trigger_positions NULL");
	zassert_equal(mt->trigger_positions[0], 1);
	zassert_equal(mt->trigger_positions[1], 2);

	/* A plain KEY behavior, not named by POSHOLD, stays ungated. */
	const struct remappr_behavior *a = remappr_keymap_cell(&km, 0, 1);

	zassert_equal(a->tap, U_A);
	zassert_is_null(a->trigger_positions, "KEY should not be gated");
}

ZTEST(blob_decode, test_poshold_bad_behavior_ref)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t trig[1] = {1};

	build_poshold(&b, 9, trig, 1); /* 9 >= num_behaviors(4) */
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST(blob_decode, test_poshold_bad_position_ref)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t trig[1] = {9}; /* 9 >= num_positions(3) */

	build_poshold(&b, 2, trig, 1);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

/* One layer of @p npos KEY-A cells, optionally with one combo over @p combo_np
 * keys (positions 0..combo_np-1). */
static void build_wide(struct bb *b, uint16_t npos, uint16_t combo_np)
{
	static uint16_t binds[REMAPPR_BEHAVIOR_POSITIONS_MAX + 1U];
	static uint16_t keys[REMAPPR_BEHAVIOR_COMBO_KEYS + 1U];

	memset(binds, 0, sizeof(binds));
	for (uint16_t i = 0; i < ARRAY_SIZE(keys); i++) {
		keys[i] = i;
	}
	bb_init(b);
	bb_layer(b, 1, npos, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, npos);
	if (combo_np != UINT16_MAX) {
		bb_combos_begin(b, 1);
		bb_combo(b, keys, combo_np, 40, REMAPPR_COMBO_ANY_LAYER, 0);
		bb_combos_end(b);
	}
	bb_finalize(b, 2, 1, 7);
}

/* Regression: a keymap wider than the engine's per-position state used to
 * decode, and every event past REMAPPR_BEHAVIOR_POSITIONS_MAX then indexed the
 * engine out of bounds. */
ZTEST(blob_decode, test_rejects_more_positions_than_the_engine_tracks)
{
	static struct remappr_behavior wide_cells[REMAPPR_BEHAVIOR_POSITIONS_MAX + 1U];
	struct remappr_config_pools wide = pools;
	struct bb b;
	struct remappr_keymap km;

	wide.cells = wide_cells;
	wide.cells_cap = ARRAY_SIZE(wide_cells);

	build_wide(&b, REMAPPR_BEHAVIOR_POSITIONS_MAX, UINT16_MAX);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &wide, &km),
		      REMAPPR_CONFIG_OK, "exactly POSITIONS_MAX fits");

	build_wide(&b, REMAPPR_BEHAVIOR_POSITIONS_MAX + 1U, UINT16_MAX);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &wide, &km),
		      REMAPPR_CONFIG_ERR_BOUNDS, "one more does not");
}

/* A combo the engine's capture cannot hold (or an empty one) could never fire. */
ZTEST(blob_decode, test_rejects_combo_wider_than_capture)
{
	struct bb b;
	struct remappr_keymap km;

	build_wide(&b, 10, REMAPPR_BEHAVIOR_COMBO_KEYS);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK, "COMBO_KEYS keys fit the capture");

	build_wide(&b, 10, REMAPPR_BEHAVIOR_COMBO_KEYS + 1U);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_BOUNDS);

	build_wide(&b, 10, 0);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_BOUNDS, "an empty combo is refused");
}

/* ---- check-only decode (remappr_config_check_keymap) ----------------------- */

/* The check gives the decode's verdict and writes no pool. */
static void expect_check_matches_decode(const struct bb *b, int want)
{
	struct remappr_keymap km;

	memset(g_behaviors, 0xA5, sizeof(g_behaviors));
	memset(g_cells, 0xA5, sizeof(g_cells));
	memset(g_combos, 0xA5, sizeof(g_combos));
	memset(g_combo_pos, 0xA5, sizeof(g_combo_pos));
	memset(g_trigger_pos, 0xA5, sizeof(g_trigger_pos));
	zassert_equal(remappr_config_check_keymap(b->buf, b->len, &pools), want);

	const uint8_t *pool_bytes[] = {(const uint8_t *)g_behaviors, (const uint8_t *)g_cells,
				       (const uint8_t *)g_combos, (const uint8_t *)g_combo_pos,
				       (const uint8_t *)g_trigger_pos};
	const size_t pool_lens[] = {sizeof(g_behaviors), sizeof(g_cells), sizeof(g_combos),
				    sizeof(g_combo_pos), sizeof(g_trigger_pos)};

	for (size_t p = 0; p < ARRAY_SIZE(pool_bytes); p++) {
		for (size_t i = 0; i < pool_lens[p]; i++) {
			zassert_equal(pool_bytes[p][i], 0xA5, "check wrote pool %u", p);
		}
	}
	zassert_equal(remappr_config_decode_keymap(b->buf, b->len, &pools, &km), want);
}

ZTEST(blob_decode, test_check_matches_decode_without_writing)
{
	static const uint16_t trig_ok[2] = {1, 2};
	static const uint16_t trig_bad_pos[1] = {9};
	static const uint16_t bad_bind[2] = {0, 5};
	struct bb b;

	build_full(&b);
	expect_check_matches_decode(&b, REMAPPR_CONFIG_OK);
	build_poshold(&b, 2, trig_ok, 2);
	expect_check_matches_decode(&b, REMAPPR_CONFIG_OK);
	build_poshold(&b, 9, trig_ok, 1);
	expect_check_matches_decode(&b, REMAPPR_CONFIG_ERR_REFERENCE);
	build_poshold(&b, 2, trig_bad_pos, 1);
	expect_check_matches_decode(&b, REMAPPR_CONFIG_ERR_REFERENCE);
	build_wide(&b, 10, REMAPPR_BEHAVIOR_COMBO_KEYS + 1U);
	expect_check_matches_decode(&b, REMAPPR_CONFIG_ERR_BOUNDS);

	bb_init(&b);
	bb_layer(&b, 1, 2, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, bad_bind, 2);
	bb_finalize(&b, 2, 1, 1);
	expect_check_matches_decode(&b, REMAPPR_CONFIG_ERR_REFERENCE);

	/* Over a pool capacity: refused by the capacity alone. */
	build_wide(&b, 65, UINT16_MAX); /* 65 cells > cells_cap 64 */
	expect_check_matches_decode(&b, REMAPPR_CONFIG_ERR_BOUNDS);
}

/* @p n two-key combos over a 1x4 keymap. */
static void build_combos(struct bb *b, uint16_t n)
{
	static const uint16_t binds[4];
	static const uint16_t keys[2] = {0, 1};

	bb_init(b);
	bb_layer(b, 1, 4, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 4);
	bb_combos_begin(b, n);
	for (uint16_t i = 0; i < n; i++) {
		bb_combo(b, keys, 2, 40, REMAPPR_COMBO_ANY_LAYER, 0);
	}
	bb_combos_end(b);
	bb_finalize(b, 2, 1, 7);
}

/* The engine runs at most COMBO_MAX combos: a push over it is refused, a
 * stored config that has more still decodes (legacy; the engine ignores them). */
ZTEST(blob_decode, test_check_refuses_more_combos_than_the_engine_runs)
{
	static struct remappr_combo combos[REMAPPR_BEHAVIOR_COMBO_MAX + 1U];
	static uint16_t positions[2U * (REMAPPR_BEHAVIOR_COMBO_MAX + 1U)];
	struct remappr_config_pools big = pools;
	struct remappr_keymap km;
	struct bb b;

	big.combos = combos;
	big.combos_cap = ARRAY_SIZE(combos);
	big.combo_positions = positions;
	big.combo_positions_cap = ARRAY_SIZE(positions);

	build_combos(&b, REMAPPR_BEHAVIOR_COMBO_MAX);
	zassert_equal(remappr_config_check_keymap(b.buf, b.len, &big), REMAPPR_CONFIG_OK);
	build_combos(&b, REMAPPR_BEHAVIOR_COMBO_MAX + 1U);
	zassert_equal(remappr_config_check_keymap(b.buf, b.len, &big), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &big, &km), REMAPPR_CONFIG_OK);
}

ZTEST(blob_decode, test_input_bounds_and_direct_combo_members)
{
	struct bb b;
	bool direct[] = {false, false, true, false};
	struct remappr_input_bounds bounds = {
		.max_positions = ARRAY_SIZE(direct), .max_layers = 1, .direct = direct,
	};

	build_combos(&b, 1);
	zassert_equal(remappr_config_check_input_keymap(b.buf, b.len, &pools, &bounds),
		      REMAPPR_CONFIG_OK);
	direct[1] = true;
	zassert_equal(remappr_config_check_input_keymap(b.buf, b.len, &pools, &bounds),
		      REMAPPR_CONFIG_ERR_REFERENCE);
	bounds.max_positions = 3;
	zassert_equal(remappr_config_check_input_keymap(b.buf, b.len, &pools, &bounds),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST_SUITE(blob_decode, NULL, NULL, NULL, NULL, NULL);
