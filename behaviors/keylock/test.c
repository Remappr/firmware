/*
 * &keylock: second press unlocks.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_keylock_locks_until_second_press)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_KEY_TOGGLE, .tap = U_A});
	press(0, MS(0));
	release(0, MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_A));
	press(0, MS(20));
	release(0, MS(30));
	zassert_true(pkg_report_empty());
}
