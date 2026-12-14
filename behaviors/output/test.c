/*
 * &output: runs its connection action on press.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static int action = -1, profile = -1, calls;

static void on_output(void *user, enum remappr_output_action a, uint8_t p)
{
	ARG_UNUSED(user);
	action = a;
	profile = p;
	calls++;
}

ZTEST(behavior_packages, test_output_fires_on_press)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_OUTPUT,
		.tap = REMAPPR_OUT_BLE, .hold = 2});
	calls = 0;
	remappr_engine_set_output_cb(&g_eng, on_output, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(calls, 1);
	zassert_equal(action, REMAPPR_OUT_BLE);
	zassert_equal(profile, 2);
}
