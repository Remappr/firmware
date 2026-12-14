/*
 * Encoder-binding suite (§4a): remappr_engine_encoder() resolves the
 * TBL_ENCODER binding for the current active layer and fires its cw/ccw/press
 * output as one complete tap (apply + immediate release, emitted synchronously).
 * Unbound directions are no-ops; a layer-specific binding shadows an any-layer
 * one; an unknown encoder index or an absent table does nothing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[2];
static struct remappr_encoder encoders[2];
static struct remappr_keymap km;

/* One layer; encoder 0 any-layer: cw -> A, ccw -> B, press -> C. */
static void build_bound(void)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	encoders[0] = (struct remappr_encoder){
		.encoder_index = 0,
		.layer = REMAPPR_ENCODER_ANY_LAYER,
		.cw = {.type = REMAPPR_BH_KEY, .tap = U_A},
		.ccw = {.type = REMAPPR_BH_KEY, .tap = U_B},
		.press = {.type = REMAPPR_BH_KEY, .tap = U_C},
	};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 2,
		.encoders = encoders,
		.num_encoders = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(encoder, test_cw_ccw_press_fire)
{
	build_bound();

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_true(cap_key_ever(U_A), "cw detent fires A");

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_CCW);
	zassert_true(cap_key_ever(U_B), "ccw detent fires B");

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_PRESS);
	zassert_true(cap_key_ever(U_C), "press fires C");

	/* Each detent is a complete tap: the final settled report is empty. */
	zassert_equal(cap_last()[0], 0, "no mods left held");
}

ZTEST(encoder, test_unbound_press_is_noop)
{
	build_bound();
	encoders[0].press = (struct remappr_behavior){0}; /* REMAPPR_BH_NONE */
	eng_start(&km);

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_PRESS);
	zassert_false(cap_key_ever(U_C), "unbound press emits nothing");
	zassert_equal(cap_count(), 0, "no report at all");
}

ZTEST(encoder, test_unknown_index_is_noop)
{
	build_bound();
	remappr_engine_encoder(&g_eng, 7, REMAPPR_ENCODER_DIR_CW);
	zassert_equal(cap_count(), 0, "unknown encoder index does nothing");
}

ZTEST(encoder, test_no_table_is_noop)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 2,
		.encoders = NULL,
		.num_encoders = 0,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_equal(cap_count(), 0, "no encoder table -> no-op");
}

/* Two bindings for encoder 0: layer 0 -> A, any-layer -> D. On the base layer
 * the exact-layer binding must win. */
static void build_layered(void)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};

	encoders[0] = (struct remappr_encoder){
		.encoder_index = 0,
		.layer = 0,
		.cw = {.type = REMAPPR_BH_KEY, .tap = U_A},
	};
	encoders[1] = (struct remappr_encoder){
		.encoder_index = 0,
		.layer = REMAPPR_ENCODER_ANY_LAYER,
		.cw = {.type = REMAPPR_BH_KEY, .tap = U_D},
	};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 1,
		.encoders = encoders,
		.num_encoders = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(encoder, test_layer_specific_wins)
{
	build_layered();
	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_true(cap_key_ever(U_A), "layer-0 binding fires A");
	zassert_false(cap_key_ever(U_D), "any-layer binding shadowed on layer 0");
}

ZTEST_SUITE(encoder, NULL, NULL, NULL, NULL, NULL);
