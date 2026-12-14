/*
 * &altrepeat: sends the opposite of the last key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

#define U_LEFT 0x50
#define U_RIGHT 0x4F

ZTEST(behavior_packages, test_altrepeat_sends_opposite)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_ALT_REPEAT});
	pkg_cells[1].tap = U_LEFT;
	press(1, MS(0));
	release(1, MS(10));
	press(0, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_RIGHT));
	release(0, MS(30));
	zassert_true(pkg_report_empty());
}
