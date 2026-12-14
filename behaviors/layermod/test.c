/*
 * &layermod: holds the layer and modifiers until release.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_layermod_layer_and_mods)
{
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_LAYER_MOD,
						   .hold = 1, .tap = 0x02});
	press(0, MS(0));
	zassert_equal(cap_mods(cap_count() - 1), 0x02);
	press(1, MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_B));
	zassert_equal(cap_mods(cap_count() - 1), 0x02);
	release(1, MS(20));
	release(0, MS(30));
	zassert_true(pkg_report_empty());
	zassert_equal(g_eng.layer_depth, 0);
}
