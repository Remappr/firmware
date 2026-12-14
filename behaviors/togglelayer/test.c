/*
 * &togglelayer: a second press turns the layer off.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_togglelayer_on_and_off)
{
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 1});
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_B));
	release(1, MS(30));
	press(0, MS(40));
	release(0, MS(50));
	press(1, MS(60));
	zassert_true(cap_has_key(cap_count() - 1, U_X));
	release(1, MS(70));
}
