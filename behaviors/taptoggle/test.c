/*
 * &taptoggle: a tap toggles the layer and a hold is momentary.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static const struct remappr_behavior cell = {
	.type = REMAPPR_BH_LAYER_TAP_TOGGLE, .hold = 1, .tapping_term_ms = 200,
};

ZTEST(behavior_packages, test_taptoggle_tap_toggles)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start_layers(cell);
	press(0, MS(0));
	release(0, MS(50));
	zassert_equal(g_eng.layer_depth, 1);
	press(0, MS(100));
	release(0, MS(150));
	zassert_equal(g_eng.layer_depth, 0);
}

ZTEST(behavior_packages, test_taptoggle_hold_is_momentary)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	pkg_start_layers(cell);
	press(0, MS(0));
	tick(MS(250));
	zassert_equal(g_eng.layer_depth, 1);
	release(0, MS(300));
	zassert_equal(g_eng.layer_depth, 0);
}
