/*
 * &stickylayer: the layer applies to the next key only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_stickylayer_next_key_only)
{
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_STICKY_LAYER, .hold = 1});
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_B));
	release(1, MS(30));
	press(1, MS(40));
	zassert_true(cap_has_key(cap_count() - 1, U_X));
	release(1, MS(50));
}
