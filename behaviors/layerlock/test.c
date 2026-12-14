/*
 * &layerlock: keeps the layer on after its momentary key lifts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_layerlock_pins_layer)
{
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1});
	pkg_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_LAYER_LOCK};
	press(0, MS(0));
	press(1, MS(10));
	release(1, MS(20));
	release(0, MS(30));
	zassert_equal(g_eng.layer_depth, 1);
	press(1, MS(40));
	release(1, MS(50));
	zassert_equal(g_eng.layer_depth, 0);
}
