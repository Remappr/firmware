/*
 * &system: runs its device action on press.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static int action = -1, calls;

static void on_system(void *user, enum remappr_system_action a)
{
	ARG_UNUSED(user);
	action = a;
	calls++;
}

ZTEST(behavior_packages, test_system_fires_on_press)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_SYSTEM,
		.tap = REMAPPR_SYS_BOOTLOADER});
	calls = 0;
	remappr_engine_set_system_cb(&g_eng, on_system, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(calls, 1);
	zassert_equal(action, REMAPPR_SYS_BOOTLOADER);
}
