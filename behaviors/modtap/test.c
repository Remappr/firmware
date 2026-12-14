/*
 * &modtap: a tap sends the key and a hold sends the modifiers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static const struct remappr_behavior cell = {
	.type = REMAPPR_BH_MOD_TAP, .hold = 0x02, .tap = U_A, .tapping_term_ms = 200,
};

ZTEST(behavior_packages, test_modtap_tap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start(cell);
	press(0, MS(0));
	release(0, MS(50));
	zassert_true(cap_key_ever(U_A));
	zassert_false(cap_mods_ever(0x02));
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_modtap_hold)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start(cell);
	press(0, MS(0));
	tick(MS(250));
	zassert_equal(cap_mods(cap_count() - 1), 0x02);
	zassert_false(cap_key_ever(U_A));
	release(0, MS(300));
	zassert_true(pkg_report_empty());
}
