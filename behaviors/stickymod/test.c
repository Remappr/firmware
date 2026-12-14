/*
 * &stickymod: modifiers apply to the next key only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_stickymod_applies_to_next_key)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_STICKY_MOD, .hold = 0x02});
	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_X));
	zassert_equal(cap_mods(cap_count() - 1), 0x02);
	release(1, MS(20));
	zassert_true(pkg_report_empty());
}
