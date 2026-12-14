/*
 * &mods: modifiers and key share one report.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_mods_mods_with_key)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_KEY_MODS,
					    .hold = 0x02, .tap = U_A});
	press(0, MS(0));
	zassert_true(cap_has_key(cap_count() - 1, U_A));
	zassert_equal(cap_mods(cap_count() - 1), 0x02);
	release(0, MS(10));
	zassert_true(pkg_report_empty());
}
