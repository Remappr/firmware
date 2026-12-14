/*
 * Leader-sequence decode suite (§43.5): the TBL_LEADER table decodes into the
 * keymap's leaders[] pool (usage lists packed into leader_usages, output by
 * BEHAVIOR-table index like combos), the table is optional, and the final gate
 * rejects an out-of-range output index or an over-length sequence (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04
#define U_G 0x0A
#define U_T 0x17

static struct remappr_behavior g_behaviors[4];
static struct remappr_behavior g_cells[8];
static struct remappr_leader_seq g_leaders[4];
static uint8_t g_leader_usages[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 4,
	.cells = g_cells,
	.cells_cap = 8,
	.leaders = g_leaders,
	.leaders_cap = 4,
	.leader_usages = g_leader_usages,
	.leader_usages_cap = 16,
};

/* 2 layers x 1 position bound to behavior 0 (KEY A), plus an optional leader
 * table that the caller fills via @p ldr. */
static void build(struct bb *b, void (*ldr)(struct bb *))
{
	static const uint16_t binds[2] = {0, 0};

	bb_init(b);
	bb_layer(b, 2, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 2);
	if (ldr != NULL) {
		ldr(b);
	}
	bb_finalize(b, 2, 1, 1);
}

static void ldr_gt_to_beh0(struct bb *b)
{
	static const uint8_t gt[] = {U_G, U_T};

	bb_leaders_begin(b, 1);
	bb_leader(b, gt, 2, 0); /* [G,T] => behavior 0 (KEY A) */
	bb_leaders_end(b);
}

ZTEST(blob_leader, test_decode_leader)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, ldr_gt_to_beh0);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_leaders, 1);
	zassert_not_null(km.leaders);
	zassert_equal(km.leaders[0].num_usages, 2);
	zassert_equal(km.leaders[0].usages[0], U_G);
	zassert_equal(km.leaders[0].usages[1], U_T);
	zassert_equal(km.leaders[0].output.type, REMAPPR_BH_KEY);
	zassert_equal(km.leaders[0].output.tap, U_A);
}

ZTEST(blob_leader, test_leader_table_optional)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_leaders, 0);
	zassert_is_null(km.leaders);
}

static void ldr_output_out_of_range(struct bb *b)
{
	static const uint8_t g[] = {U_G};

	bb_leaders_begin(b, 1);
	bb_leader(b, g, 1, 5); /* behavior 5 >= num_behaviors 1 */
	bb_leaders_end(b);
}

ZTEST(blob_leader, test_output_index_out_of_range)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, ldr_output_out_of_range);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

static void ldr_too_long(struct bb *b)
{
	/* REMAPPR_BEHAVIOR_LEADER_MAX is 5; a 6-key sequence can never match. */
	static const uint8_t six[] = {U_G, U_T, U_G, U_T, U_G, U_T};

	bb_leaders_begin(b, 1);
	bb_leader(b, six, 6, 0);
	bb_leaders_end(b);
}

ZTEST(blob_leader, test_sequence_too_long)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, ldr_too_long);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST_SUITE(blob_leader, NULL, NULL, NULL, NULL, NULL);
