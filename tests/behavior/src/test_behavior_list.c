/*
 * GET_BEHAVIORS body (remappr/behavior_info.h): the built behaviors in ID
 * order, what the keymap uses, the outputs each one misses, and paging.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/behavior_info.h>

#include "behavior_list_util.h"

static const struct remappr_behavior cells[4] = {
	{.type = REMAPPR_BH_KEY, .tap = 0x04},
	{.type = REMAPPR_BH_MOUSE},
	{.type = REMAPPR_BH_KEY, .tap = 0x05},
	{.type = REMAPPR_BH_TRANS},
};
static const struct remappr_keymap km = {
	.cells = cells, .num_layers = 2, .num_positions = 2,
};

ZTEST(behavior_list, test_scan_marks_used_behaviors)
{
	struct remappr_behavior_usage u;

	remappr_behavior_usage_scan(&km, &u);
	zassert_true(bl_used(&u, REMAPPR_BH_KEY));
	zassert_true(bl_used(&u, REMAPPR_BH_MOUSE));
	zassert_false(bl_used(&u, REMAPPR_BH_MOD_TAP));
	zassert_equal(u.inert_cells, 0U, "every behavior is built here");

	remappr_behavior_usage_scan(NULL, &u);
	zassert_false(bl_used(&u, REMAPPR_BH_KEY));
}

ZTEST(behavior_list, test_every_built_behavior_listed_in_id_order)
{
	struct remappr_behavior_usage u;
	uint8_t buf[1024];
	int len;

	remappr_behavior_usage_scan(&km, &u);
	len = remappr_behavior_list(&u, 0, buf, sizeof(buf));
	zassert_true(len > (int)REMAPPR_BEHAVIOR_LIST_HDR_LEN);
	zassert_equal(buf[0], buf[2], "one page holds them all");
	zassert_equal(bl_walk(buf, (size_t)len), buf[2], "entries in ID order, lengths add up");

	const uint8_t *key = bl_find(buf, (size_t)len, REMAPPR_BH_KEY);

	zassert_not_null(key);
	zassert_equal(key[1], REMAPPR_BEHAVIOR_LIST_BUILT | REMAPPR_BEHAVIOR_LIST_USED);
	zassert_equal(key[2], 0U);
	if (IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_NAMES)) {
		zassert_mem_equal(&key[4], "key", 3);
		zassert_equal(key[3], 3U);
	}

	const uint8_t *mt = bl_find(buf, (size_t)len, REMAPPR_BH_STICKY_MOD);

	zassert_not_null(mt);
	zassert_equal(mt[1], REMAPPR_BEHAVIOR_LIST_BUILT, "built, not used");
}

ZTEST(behavior_list, test_missing_output_reported)
{
	struct remappr_behavior_usage u;
	uint8_t buf[1024];

	remappr_behavior_usage_scan(&km, &u);

	const int len = remappr_behavior_list(&u, 0, buf, sizeof(buf));
	const uint8_t *mouse = bl_find(buf, (size_t)len, REMAPPR_BH_MOUSE);
	const bool pointer = IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_OUTPUT_POINTER);

	zassert_not_null(mouse);
	zassert_equal(mouse[2], pointer ? 0U : REMAPPR_BEHAVIOR_OUT_POINTER);
	zassert_equal((mouse[1] & REMAPPR_BEHAVIOR_LIST_MISSING) != 0U, !pointer);
}

ZTEST(behavior_list, test_pages_join_to_the_whole_list)
{
	struct remappr_behavior_usage u;
	uint8_t whole[1024];
	uint8_t joined[1024];
	size_t at = 0U;
	uint8_t start = 0U;

	remappr_behavior_usage_scan(&km, &u);

	const int len = remappr_behavior_list(&u, 0, whole, sizeof(whole));

	do {
		uint8_t page[REMAPPR_BEHAVIOR_LIST_HDR_LEN + 24U];
		const int n = remappr_behavior_list(&u, start, page, sizeof(page));

		zassert_true(n > 0);
		zassert_equal(page[0], whole[0], "total is the same on every page");
		zassert_equal(page[1], start);
		zassert_true(page[2] > 0U);
		memcpy(&joined[at], &page[REMAPPR_BEHAVIOR_LIST_HDR_LEN],
		       (size_t)n - REMAPPR_BEHAVIOR_LIST_HDR_LEN);
		at += (size_t)n - REMAPPR_BEHAVIOR_LIST_HDR_LEN;
		start += page[2];
	} while (start < whole[0]);
	zassert_equal(at, (size_t)len - REMAPPR_BEHAVIOR_LIST_HDR_LEN);
	zassert_mem_equal(joined, &whole[REMAPPR_BEHAVIOR_LIST_HDR_LEN], at);

	uint8_t past[REMAPPR_BEHAVIOR_LIST_HDR_LEN];

	zassert_equal(remappr_behavior_list(&u, whole[0], past, sizeof(past)),
		      (int)REMAPPR_BEHAVIOR_LIST_HDR_LEN, "past the end: an empty page");
	zassert_equal(past[2], 0U);
}

ZTEST(behavior_list, test_buffer_too_small)
{
	struct remappr_behavior_usage u;
	uint8_t buf[REMAPPR_BEHAVIOR_LIST_HDR_LEN + REMAPPR_BEHAVIOR_LIST_ENTRY_LEN - 1U];

	remappr_behavior_usage_scan(&km, &u);
	zassert_equal(remappr_behavior_list(&u, 0, buf, REMAPPR_BEHAVIOR_LIST_HDR_LEN - 1U), -1);
	zassert_equal(remappr_behavior_list(&u, 0, buf, sizeof(buf)), -1);
}

ZTEST_SUITE(behavior_list, NULL, NULL, NULL, NULL, NULL);
