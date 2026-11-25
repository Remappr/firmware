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
	zassert_true(remappr_behavior_type_present(REMAPPR_BH_CONSUMER));
	zassert_true(remappr_behavior_type_present(REMAPPR_BH_MOUSE), "pulled in by &mousebtn");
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

ZTEST_SUITE(behavior_selection, NULL, NULL, NULL, NULL, NULL);
