/*
 * What the chosen set builds: the chosen behaviors and an alias's target, the
 * families they need, and nothing else.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/behavior.h>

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

ZTEST_SUITE(behavior_selection, NULL, NULL, NULL, NULL, NULL);
