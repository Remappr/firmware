/*
 * &repeat: sends the last key again.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_repeat_repeats_last_key)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_KEY_REPEAT});
	press(1, MS(0));
	release(1, MS(10));
	zassert_true(pkg_report_empty());
	press(0, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_X));
	release(0, MS(30));
	zassert_true(pkg_report_empty());
}
