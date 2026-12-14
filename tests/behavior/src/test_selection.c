/*
 * What the chosen set builds: the chosen behaviors and an alias's target, the
 * families they need, and nothing else.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/behavior.h>
#include <remappr/behavior_info.h>

#include "behavior_list_util.h"

ZTEST(behavior_selection, test_chosen_behaviors_are_built)
{
	zassert_true(remappr_behavior_type_present(REMAPPR_BH_KEY));
	zassert_true(remappr_behavior_type_present(REMAPPR_BH_MOD_TAP));
	zassert_true(remappr_behavior_type_present(REMAPPR_BH_MACRO));
	zassert_equal(remappr_behavior_type_present(REMAPPR_BH_CONSUMER),
		      IS_ENABLED(CONFIG_REMAPPR_BH_CONSUMER));
	zassert_equal(remappr_behavior_type_present(REMAPPR_BH_MOUSE),
		      IS_ENABLED(CONFIG_REMAPPR_BH_MOUSEBTN), "pulled in by &mousebtn");
	zassert_false(remappr_behavior_type_present(REMAPPR_BH_SYS_CTRL));
	zassert_false(remappr_behavior_type_present(REMAPPR_BH_LEADER));
	zassert_false(REMAPPR_BEHAVIOR_ALL_BUILT);
}

ZTEST(behavior_selection, test_only_needed_families_are_built)
{
	zassert_true(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	zassert_true(REMAPPR_BEHAVIOR_HAS_MACROS);
	zassert_false(REMAPPR_BEHAVIOR_HAS_SEQUENCES, "no tap-dance or leader chosen");
	zassert_false(REMAPPR_BEHAVIOR_HAS_UNICODE);
}

ZTEST(behavior_selection, test_unbuilt_behavior_state_is_left_out)
{
	/* &mouse's three per-key fields are 4 of the 28 bytes. */
	zassert_equal(sizeof(struct remappr_pos_state), REMAPPR_BH_BUILT_MOUSE ? 28U : 24U);
	zassert_equal(REMAPPR_BEHAVIOR_HAS_CONSUMER_CHANNEL, REMAPPR_BH_BUILT_CONSUMER,
		      "no Consumer binding here, so the channel follows &consumer");
	zassert_false(REMAPPR_BH_BUILT_SYSCONTROL || REMAPPR_BH_BUILT_AUTOLAYER ||
		      REMAPPR_BH_BUILT_GUILOCK || REMAPPR_BH_BUILT_SECURE);
}

/* A stored keymap that binds a behavior this image lacks: GET_BEHAVIORS lists
 * it, unbuilt and nameless, and counts its keys. */
ZTEST(behavior_selection, test_unbuilt_behavior_in_use_is_listed)
{
	static const struct remappr_behavior cells[3] = {
		{.type = REMAPPR_BH_LEADER},
		{.type = REMAPPR_BH_KEY, .tap = 0x04},
		{.type = REMAPPR_BH_LEADER},
	};
	static const struct remappr_keymap km = {
		.cells = cells, .num_layers = 1, .num_positions = 3,
	};
	struct remappr_behavior_usage u;
	uint8_t buf[512];

	remappr_behavior_usage_scan(&km, &u);
	zassert_equal(u.inert_cells, 2U);

	const int len = remappr_behavior_list(&u, 0, buf, sizeof(buf));

	zassert_equal(bl_walk(buf, (size_t)len), buf[0], "one page, in ID order");
	zassert_equal(buf[3] | (buf[4] << 8), 2, "inert keys in the header");

	const uint8_t *leader = bl_find(buf, (size_t)len, REMAPPR_BH_LEADER);

	zassert_not_null(leader);
	zassert_equal(leader[1], REMAPPR_BEHAVIOR_LIST_USED, "used, not built");
	zassert_equal(leader[3], 0U, "no name for a behavior the image lacks");
	zassert_is_null(bl_find(buf, (size_t)len, REMAPPR_BH_SYS_CTRL), "neither built nor used");

	const uint8_t *key = bl_find(buf, (size_t)len, REMAPPR_BH_KEY);

	zassert_not_null(key);
	zassert_equal(key[3], IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_NAMES) ? 3U : 0U);
}

ZTEST_SUITE(behavior_selection, NULL, NULL, NULL, NULL, NULL);
