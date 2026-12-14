/*
 * &guilock: toggles the GUI-key mask.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_guilock_toggles)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_GUI_LOCK,
		.tap = REMAPPR_LOCK_TOGGLE});
	press(0, MS(0));
	release(0, MS(10));
	zassert_true(g_eng.gui_locked);
	press(0, MS(20));
	release(0, MS(30));
	zassert_false(g_eng.gui_locked);
}
