/*
 * &setbase: the base layer stays changed after release.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_setbase_changes_base)
{
	pkg_start_layers((struct remappr_behavior){.type = REMAPPR_BH_TO, .hold = 1});
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(g_eng.base_layer, 1);
	press(1, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_B));
	release(1, MS(30));
}
