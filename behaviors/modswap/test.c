/*
 * &modswap: the held modifiers pick which sub-behavior runs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static const struct remappr_behavior subs[] = {
	{.type = REMAPPR_BH_KEY, .tap = U_A},
	{.type = REMAPPR_BH_KEY, .tap = U_B},
};

static void start(void)
{
	pkg_start((struct remappr_behavior){
		.type = REMAPPR_BH_MOD_MORPH, .hold = REMAPPR_MOD_LSHIFT, .sub_count = 2,
	});
	pkg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_LSHIFT};
	pkg_km.subs = subs;
	pkg_km.num_subs = ARRAY_SIZE(subs);
}

ZTEST(behavior_packages, test_modswap_unmorphed)
{
	start();
	press(0, MS(0));
	zassert_true(cap_key_ever(U_A));
	zassert_false(cap_key_ever(U_B));
	release(0, MS(10));
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_modswap_morphed)
{
	start();
	press(1, MS(0));
	press(0, MS(10));
	zassert_true(cap_key_ever(U_B));
	zassert_false(cap_key_ever(U_A));
	release(0, MS(20));
	release(1, MS(30));
	zassert_true(pkg_report_empty());
}
