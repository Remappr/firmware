/*
 * &secure: swallows other keys until unlocked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_secure_locks_and_unlocks)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_SECURE,
		.tap = REMAPPR_LOCK_TOGGLE});
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20));
	release(1, MS(30));
	zassert_false(cap_key_ever(U_X));
	press(0, MS(40));
	release(0, MS(50));
	press(1, MS(60));
	release(1, MS(70));
	zassert_true(cap_key_ever(U_X));
	zassert_true(pkg_report_empty());
}
