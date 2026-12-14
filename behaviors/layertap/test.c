/*
 * &layertap: a tap sends the key and a hold turns the layer on.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static const struct remappr_behavior cell = {
	.type = REMAPPR_BH_LAYER_TAP, .hold = 1, .tap = U_A, .tapping_term_ms = 200,
};

ZTEST(behavior_packages, test_layertap_tap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start_layers(cell);
	press(0, MS(0));
	release(0, MS(50));
	zassert_true(cap_key_ever(U_A));
	zassert_equal(g_eng.layer_depth, 0);
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_layertap_hold)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start_layers(cell);
	press(0, MS(0));
	tick(MS(250));
	press(1, MS(260));
	zassert_true(cap_has_key(cap_count() - 1, U_B));
	release(1, MS(270));
	release(0, MS(280));
	zassert_false(cap_key_ever(U_A));
	zassert_equal(g_eng.layer_depth, 0);
	zassert_true(pkg_report_empty());
}
