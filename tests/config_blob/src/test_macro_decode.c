/*
 * Macro-table decode suite (§43.5): the optional TBL_MACRO decodes into the
 * macros + shared macro_steps pools, a REMAPPR_BH_MACRO cell carries its macro
 * index in `tap`, and the final gate rejects a macro index that is out of range
 * (§21).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_C    0x06
#define U_LCTL 0xE0

static struct remappr_behavior g_behaviors[8];
static struct remappr_behavior g_cells[8];
static struct remappr_combo g_combos[2];
static uint16_t g_combo_pos[8];
static struct remappr_macro g_macros[4];
static struct remappr_macro_step g_macro_steps[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 8,
	.cells = g_cells,
	.cells_cap = 8,
	.combos = g_combos,
	.combos_cap = 2,
	.combo_positions = g_combo_pos,
	.combo_positions_cap = 8,
	.macros = g_macros,
	.macros_cap = 4,
	.macro_steps = g_macro_steps,
	.macro_steps_cap = 16,
};

/*
 * 1 layer × 1 position. Behavior 0 = MACRO ref 0. Macro 0 = Ctrl+C:
 * PRESS LCTRL, TAP C, RELEASE LCTRL.
 */
static void build_ctrl_c(struct bb *b)
{
	static const uint16_t binds[1] = {0};

	bb_init(b);
	bb_layer(b, 1, 1, 200, 0);

	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_MACRO, 0, 0, /*tap=macro idx*/ 0, 0, 0, 0, 0);
	bb_behaviors_end(b);

	bb_macros_begin(b, 1);
	bb_macro_begin(b, 3);
	bb_macro_step(b, REMAPPR_MACRO_PRESS, U_LCTL);
	bb_macro_step(b, REMAPPR_MACRO_TAP, U_C);
	bb_macro_step(b, REMAPPR_MACRO_RELEASE, U_LCTL);
	bb_macros_end(b);

	bb_bindings(b, binds, 1);
	bb_finalize(b, 1, REMAPPR_BLOB_READER_VERSION, 1);
}

ZTEST(blob_macro, test_decodes_macro_table)
{
	struct bb b;
	struct remappr_keymap km;

	build_ctrl_c(&b);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_macros, 1);
	zassert_not_null(km.macros);
	zassert_equal(km.macros[0].num_steps, 3);

	const struct remappr_macro_step *s = km.macros[0].steps;

	zassert_equal(s[0].op, REMAPPR_MACRO_PRESS);
	zassert_equal(s[0].arg, U_LCTL);
	zassert_equal(s[1].op, REMAPPR_MACRO_TAP);
	zassert_equal(s[1].arg, U_C);
	zassert_equal(s[2].op, REMAPPR_MACRO_RELEASE);
	zassert_equal(s[2].arg, U_LCTL);

	/* The cell is a MACRO behavior whose `tap` indexes macro 0. */
	const struct remappr_behavior *cell = remappr_keymap_cell(&km, 0, 0);

	zassert_equal(cell->type, REMAPPR_BH_MACRO);
	zassert_equal(cell->tap, 0);
}

/* A BH_MACRO referencing a non-existent macro must be rejected (§21). */
ZTEST(blob_macro, test_rejects_out_of_range_macro_ref)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_MACRO, 0, 0, /*tap=*/ 5, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_macros_begin(&b, 1);
	bb_macro_begin(&b, 1);
	bb_macro_step(&b, REMAPPR_MACRO_TAP, U_C);
	bb_macros_end(&b);
	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 1, REMAPPR_BLOB_READER_VERSION, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

/* No TBL_MACRO at all → num_macros 0, decode still OK (optional table). */
ZTEST(blob_macro, test_absent_macro_table_is_ok)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_C, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 1, REMAPPR_BLOB_READER_VERSION, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_macros, 0);
	zassert_is_null(km.macros);
}

ZTEST_SUITE(blob_macro, NULL, NULL, NULL, NULL, NULL);
