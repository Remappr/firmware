/*
 * &autolayer: pointer motion turns the layer on, idle turns it off.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_autolayer_follows_pointer)
{
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_AUTO_LAYER, .hold = 1});
	press(0, MS(0));
	release(0, MS(10));
	remappr_engine_pointer_active(&g_eng, MS(20));
	press(1, MS(30));
	release(1, MS(40));
	zassert_true(cap_key_ever(U_B));
	tick(MS(20 + REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS + 10));
	zassert_false(g_eng.auto_layer_pushed);
	zassert_equal(g_eng.layer_depth, 0U);
	press(1, MS(1000));
	release(1, MS(1010));
	zassert_true(cap_key_ever(U_X));
	zassert_true(pkg_report_empty());
}
