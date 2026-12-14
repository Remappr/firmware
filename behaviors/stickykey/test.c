/*
 * &stickykey: held until the next key lifts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_stickykey_held_until_next_key_lifts)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_STICKY_KEY, .tap = U_A});
	press(0, MS(0));
	release(0, MS(5));
	zassert_true(cap_has_key(cap_count() - 1, U_A));
	press(1, MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_A));
	zassert_true(cap_has_key(cap_count() - 1, U_X));
	release(1, MS(20));
	zassert_true(pkg_report_empty());
}
