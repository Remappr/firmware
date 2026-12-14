/*
 * Engine position storage (memory sweep 2026-11 #6): an engine's per-position
 * state is sized by its image (remappr_engine_set_positions), not by the widest
 * keymap the decoder accepts. The keyboard gives its engine its own positions
 * plus the slot an encoder tap borrows (KB_ENGINE_POSITIONS).
 *
 * A headless keyboard image (no keymap node) has one inert position, so its
 * floor is 1 + 1 slots. It still takes whatever keymap the app pushes, which is
 * usually wider than that (the bench soak blob binds F13..F24 on 12 positions).
 * These cases are what such an image needs from the floor: it types from the
 * positions it has, refuses the ones it cannot hold without touching memory
 * past its storage, fires an encoder tap from the borrowed slot, and never lets
 * that slot alias a real key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the engine's position storage, no abstraction

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_F13 0x68
#define U_F14 0x69

#define HEADLESS_POSITIONS 1U
#define HEADLESS_FLOOR     (HEADLESS_POSITIONS + 1U) /* + the encoder-tap slot */
#define SOAK_POSITIONS     12U                       /* F13..F24 */

/* The floor's storage, with a canary behind it: an engine that indexed past
 * its pos_cap would write into the canary. */
static struct {
	struct remappr_pos_state pos[HEADLESS_FLOOR];
	uint8_t canary[64];
} g_store;

static struct remappr_engine g_floor;

static struct remappr_behavior g_cells[SOAK_POSITIONS];
static struct remappr_encoder g_encoders[1];
static struct remappr_keymap g_km;

static void canary_fill(void)
{
	memset(g_store.canary, 0xA5, sizeof(g_store.canary));
}

static bool canary_intact(void)
{
	for (size_t i = 0; i < sizeof(g_store.canary); i++) {
		if (g_store.canary[i] != 0xA5U) {
			return false;
		}
	}
	return true;
}

/* A pushed keymap @p positions wide, position i typing F13 + i, with one
 * any-layer encoder binding (cw -> A) when @p encoder is set. */
static void floor_start(uint16_t positions, bool encoder)
{
	memset(g_cells, 0, sizeof(g_cells));
	for (uint16_t i = 0; i < positions; i++) {
		g_cells[i] = (struct remappr_behavior){
			.type = REMAPPR_BH_KEY, .tap = (uint8_t)(U_F13 + i)};
	}
	g_encoders[0] = (struct remappr_encoder){
		.encoder_index = 0,
		.layer = REMAPPR_ENCODER_ANY_LAYER,
		.cw = {.type = REMAPPR_BH_KEY, .tap = U_A},
	};
	g_km = (struct remappr_keymap){
		.cells = g_cells,
		.num_layers = 1,
		.num_positions = positions,
		.encoders = encoder ? g_encoders : NULL,
		.num_encoders = encoder ? 1U : 0U,
		.default_tapping_term_ms = 200,
	};
	memset(&g_cap, 0, sizeof(g_cap));
	canary_fill();
	remappr_engine_set_positions(&g_floor, g_store.pos, HEADLESS_FLOOR);
	remappr_engine_init(&g_floor, &g_km, cap_cb, NULL);
}

static void floor_tap(uint16_t pos, uint32_t t)
{
	remappr_engine_key(&g_floor, pos, true, t);
	remappr_engine_key(&g_floor, pos, false, t + MS(5));
}

ZTEST(engine_positions, test_floor_types_a_wider_pushed_keymap)
{
	floor_start(SOAK_POSITIONS, false);
	zassert_equal(g_floor.pos_cap, HEADLESS_FLOOR, "init keeps the storage size");

	floor_tap(0, MS(0));
	zassert_true(cap_key_ever(U_F13), "the position the image has types");

	/* Every other soak position is past the floor: refused, counted, silent. */
	for (uint16_t pos = HEADLESS_FLOOR; pos < SOAK_POSITIONS; pos++) {
		floor_tap(pos, MS(20U * pos));
	}
	for (uint16_t pos = HEADLESS_FLOOR; pos < SOAK_POSITIONS; pos++) {
		zassert_false(cap_key_ever((uint8_t)(U_F13 + pos)),
			      "position %u past the floor emits nothing", pos);
	}
	zassert_equal(g_floor.stats.dropped_positions, 2U * (SOAK_POSITIONS - HEADLESS_FLOOR),
		      "each refused edge is counted");
	zassert_true(canary_intact(), "nothing past the storage was touched");
	zassert_equal(cap_last()[0], 0, "no key left held");
}

ZTEST(engine_positions, test_encoder_tap_borrows_the_floor_slot)
{
	floor_start(HEADLESS_POSITIONS, true);

	remappr_engine_encoder(&g_floor, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_true(cap_key_ever(U_A), "the detent fires from the borrowed slot");
	zassert_false(g_store.pos[HEADLESS_FLOOR - 1U].down, "the slot is free again");

	/* The real position is unaffected by the tap. */
	floor_tap(0, MS(10));
	zassert_true(cap_key_ever(U_F13), "position 0 still types");
	zassert_true(canary_intact(), "nothing past the storage was touched");
}

ZTEST(engine_positions, test_keymap_filling_the_engine_disables_encoder_taps)
{
	/* No free slot left: the tap must not borrow position 1, a real key. */
	floor_start(HEADLESS_FLOOR, true);

	remappr_engine_encoder(&g_floor, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_equal(cap_count(), 0, "no tap without a free slot");

	floor_tap(1, MS(10));
	zassert_true(cap_key_ever(U_F14), "the last position is a key like any other");
}

ZTEST(engine_positions, test_init_clears_the_storage_and_keeps_it)
{
	memset(g_store.pos, 0x5A, sizeof(g_store.pos));
	floor_start(HEADLESS_POSITIONS, false);

	zassert_equal_ptr(g_floor.pos, g_store.pos, "init keeps the caller's storage");
	for (uint16_t i = 0; i < HEADLESS_FLOOR; i++) {
		zassert_false(g_store.pos[i].down, "position %u cleared", i);
		zassert_false(g_store.pos[i].release_pending, "position %u cleared", i);
		zassert_equal(g_store.pos[i].pushed_layer, -1, "position %u has no layer", i);
	}
}

ZTEST(engine_positions, test_engine_without_storage_refuses_every_event)
{
	static struct remappr_engine bare;

	floor_start(HEADLESS_POSITIONS, true);
	remappr_engine_init(&bare, &g_km, cap_cb, NULL);

	remappr_engine_key(&bare, 0, true, MS(0));
	remappr_engine_key(&bare, 0, false, MS(5));
	remappr_engine_encoder(&bare, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_equal(cap_count(), 0, "nothing fires");
	zassert_equal(bare.stats.dropped_positions, 2U, "both edges refused");
}

ZTEST_SUITE(engine_positions, NULL, NULL, NULL, NULL, NULL);
