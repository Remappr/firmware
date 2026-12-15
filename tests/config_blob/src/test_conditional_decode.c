/*
 * Conditional-layer decode suite (§44.3): the TBL_CONDITIONAL table decodes into
 * the keymap's conditionals[] pool (if-layer lists packed into conditional_if),
 * the table is optional, and the final gate rejects layer indices outside the
 * keymap's layer count (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04

static struct remappr_behavior g_behaviors[4];
static struct remappr_behavior g_cells[8];
static struct remappr_conditional g_conds[4];
static uint8_t g_cond_if[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 4,
	.cells = g_cells,
	.cells_cap = 8,
	.conditionals = g_conds,
	.conditionals_cap = 4,
	.conditional_if = g_cond_if,
	.conditional_if_cap = 16,
};

/* 4 layers x 1 position, all bound to behavior 0 (KEY A), plus one optional
 * conditional table that the caller fills via @p cond. */
static void build(struct bb *b, void (*cond)(struct bb *))
{
	static const uint16_t binds[4] = {0, 0, 0, 0};

	bb_init(b);
	bb_layer(b, 4, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 4);
	if (cond != NULL) {
		cond(b);
	}
	bb_finalize(b, 2, 1, 1);
}

static void cond_if12_then3(struct bb *b)
{
	static const uint8_t if12[] = {1, 2};

	bb_conditionals_begin(b, 1);
	bb_conditional(b, if12, 2, 3);
	bb_conditionals_end(b);
}

ZTEST(blob_conditional, test_decode_conditional)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, cond_if12_then3);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_conditionals, 1);
	zassert_not_null(km.conditionals);
	zassert_equal(km.conditionals[0].num_if, 2);
	zassert_equal(km.conditionals[0].then_layer, 3);
	zassert_equal(km.conditionals[0].if_layers[0], 1);
	zassert_equal(km.conditionals[0].if_layers[1], 2);
}

ZTEST(blob_conditional, test_conditional_table_optional)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_conditionals, 0);
	zassert_is_null(km.conditionals);
}

static void cond_then_out_of_range(struct bb *b)
{
	static const uint8_t if01[] = {0, 1};

	bb_conditionals_begin(b, 1);
	bb_conditional(b, if01, 2, 4); /* then_layer 4 >= num_layers 4 */
	bb_conditionals_end(b);
}

ZTEST(blob_conditional, test_then_layer_out_of_range)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, cond_then_out_of_range);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

static void cond_if_out_of_range(struct bb *b)
{
	static const uint8_t bad[] = {1, 9}; /* if-layer 9 >= num_layers 4 */

	bb_conditionals_begin(b, 1);
	bb_conditional(b, bad, 2, 3);
	bb_conditionals_end(b);
}

ZTEST(blob_conditional, test_if_layer_out_of_range)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, cond_if_out_of_range);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

/* @p n conditionals "if 1 then 2" over the 4-layer keymap. */
static void build_conds(struct bb *b, uint16_t n)
{
	static const uint16_t binds[4] = {0, 0, 0, 0};
	static const uint8_t if1[] = {1};

	bb_init(b);
	bb_layer(b, 4, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 4);
	bb_conditionals_begin(b, n);
	for (uint16_t i = 0; i < n; i++) {
		bb_conditional(b, if1, 1, 2);
	}
	bb_conditionals_end(b);
	bb_finalize(b, 2, 1, 1);
}

/* The engine's active mask is a u32: a push past 32 rules is refused, a
 * stored config past it still decodes (legacy; the engine ignores the rest). */
ZTEST(blob_conditional, test_check_refuses_more_than_32_conditionals)
{
	static struct remappr_conditional conds[33];
	static uint8_t ifs[33];
	struct remappr_config_pools big = pools;
	struct remappr_keymap km;
	struct bb b;

	big.conditionals = conds;
	big.conditionals_cap = ARRAY_SIZE(conds);
	big.conditional_if = ifs;
	big.conditional_if_cap = ARRAY_SIZE(ifs);

	build_conds(&b, 32);
	zassert_equal(remappr_config_check_keymap(b.buf, b.len, &big), REMAPPR_CONFIG_OK);
	build_conds(&b, 33);
	zassert_equal(remappr_config_check_keymap(b.buf, b.len, &big), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &big, &km), REMAPPR_CONFIG_OK);
}

/* A bad layer reference is refused by the check alone, which writes nothing. */
ZTEST(blob_conditional, test_check_refuses_bad_layer_without_writing)
{
	struct bb b;

	memset(g_conds, 0xA5, sizeof(g_conds));
	memset(g_cond_if, 0xA5, sizeof(g_cond_if));
	build(&b, cond_if_out_of_range);
	zassert_equal(remappr_config_check_keymap(b.buf, b.len, &pools),
		      REMAPPR_CONFIG_ERR_REFERENCE);
	build(&b, cond_if12_then3);
	zassert_equal(remappr_config_check_keymap(b.buf, b.len, &pools), REMAPPR_CONFIG_OK);
	for (size_t i = 0; i < sizeof(g_cond_if); i++) {
		zassert_equal(g_cond_if[i], 0xA5);
	}
	for (size_t i = 0; i < sizeof(g_conds); i++) {
		zassert_equal(((const uint8_t *)g_conds)[i], 0xA5);
	}
}

ZTEST_SUITE(blob_conditional, NULL, NULL, NULL, NULL, NULL);
