/*
 * &autocorrect: toggles autocorrect and reports the new state.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static bool state;
static int calls;

static void on_autocorrect(void *user, bool enabled)
{
	ARG_UNUSED(user);
	state = enabled;
	calls++;
}

ZTEST(behavior_packages, test_autocorrect_toggles)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_AUTOCORRECT,
		.tap = REMAPPR_LOCK_TOGGLE});
	calls = 0;
	remappr_engine_set_autocorrect_cb(&g_eng, on_autocorrect, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(calls, 1);
	zassert_true(state);
	press(0, MS(20));
	release(0, MS(30));
	zassert_equal(calls, 2);
	zassert_false(state);
}
