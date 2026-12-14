/*
 * Composite-behavior decode suite (§43.3): the SUBS table + composite cell
 * fields (sub_index / sub_count) decode into the keymap's subs[] pool, and the
 * final gate rejects sub references that fall outside that pool (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04
#define U_B 0x05

static struct remappr_behavior g_behaviors[8];
static struct remappr_behavior g_cells[16];
static struct remappr_combo g_combos[4];
static uint16_t g_combo_pos[16];
static struct remappr_behavior g_subs[8];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 8,
	.cells = g_cells,
	.cells_cap = 16,
	.combos = g_combos,
	.combos_cap = 4,
	.combo_positions = g_combo_pos,
	.combo_positions_cap = 16,
	.subs = g_subs,
	.subs_cap = 8,
};

/*
 * 1 layer × 1 position. Behavior 0 = MOD_MORPH (shift => sub[1]=B, else
 * sub[0]=A), referencing subs[0..2). SUBS: [KEY A, KEY B].
 */
static void build_morph(struct bb *b)
{
	static const uint16_t binds[1] = {0};

	bb_init(b);
	bb_layer(b, 1, 1, 200, 0);

	bb_behaviors_begin(b, 1);
	/* type, flavor, flags, tap, hold(=trigger mask), term, quick, prior,
	 * sub_index, sub_count */
	bb_behavior_ex(b, REMAPPR_BH_MOD_MORPH, 0,
		       REMAPPR_BHF_MORPH_SUPPRESS_MODS, 0, REMAPPR_MOD_LSHIFT,
		       0, 0, 0, /*sub_index*/ 0, /*sub_count*/ 2);
	bb_behaviors_end(b);

	bb_subs_begin(b, 2);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_subs_end(b);

	bb_bindings(b, binds, 1);
	bb_finalize(b, 2, 1, 1);
}

ZTEST(blob_composite, test_decode_mod_morph)
{
	struct bb b;
	struct remappr_keymap km;

	build_morph(&b);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	const struct remappr_behavior *cell = remappr_keymap_cell(&km, 0, 0);

	zassert_equal(cell->type, REMAPPR_BH_MOD_MORPH);
	zassert_equal(cell->hold, REMAPPR_MOD_LSHIFT, "trigger mask decoded");
	zassert_equal(cell->flags & REMAPPR_BHF_MORPH_SUPPRESS_MODS,
		      REMAPPR_BHF_MORPH_SUPPRESS_MODS, "suppress flag decoded");
	zassert_equal(cell->sub_index, 0);
	zassert_equal(cell->sub_count, 2);

	/* subs pool populated and reachable via the accessor. */
	zassert_equal(km.num_subs, 2);
	zassert_equal(remappr_keymap_sub(&km, cell, 0)->tap, U_A,
		      "unmorphed sub = A");
	zassert_equal(remappr_keymap_sub(&km, cell, 1)->tap, U_B,
		      "morphed sub = B");
	zassert_is_null(remappr_keymap_sub(&km, cell, 2), "out of range => NULL");
}

/* A composite cell whose sub range overruns the subs pool is rejected. */
ZTEST(blob_composite, test_sub_reference_out_of_range)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);

	bb_behaviors_begin(&b, 1);
	/* sub_index 1 + sub_count 2 = 3 > num_subs(2). */
	bb_behavior_ex(&b, REMAPPR_BH_MOD_MORPH, 0, 0, 0, REMAPPR_MOD_LSHIFT,
		       0, 0, 0, 1, 2);
	bb_behaviors_end(&b);

	bb_subs_begin(&b, 2);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_subs_end(&b);

	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

/* SUBS is optional: a blob without it decodes with num_subs == 0. */
ZTEST(blob_composite, test_subs_table_optional)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_subs, 0);
	zassert_is_null(km.subs);
}

/* Tap-dance: an N-ary composite (sub_count = 3) decodes its full sub range. */
ZTEST(blob_composite, test_decode_tap_dance_nary)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);

	bb_behaviors_begin(&b, 1);
	bb_behavior_ex(&b, REMAPPR_BH_TAP_DANCE, 0, 0, 0, 0, 200, 0, 0,
		       /*sub_index*/ 0, /*sub_count*/ 3);
	bb_behaviors_end(&b);

	bb_subs_begin(&b, 3);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x06 /*C*/, 0, 0, 0, 0);
	bb_subs_end(&b);

	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	const struct remappr_behavior *cell = remappr_keymap_cell(&km, 0, 0);

	zassert_equal(cell->type, REMAPPR_BH_TAP_DANCE);
	zassert_equal(cell->sub_count, 3);
	zassert_equal(cell->tapping_term_ms, 200);
	zassert_equal(km.num_subs, 3);
	zassert_equal(remappr_keymap_sub(&km, cell, 2)->tap, 0x06, "3rd sub = C");
}

ZTEST_SUITE(blob_composite, NULL, NULL, NULL, NULL, NULL);
