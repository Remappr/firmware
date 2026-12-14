/*
 * &multitap: the tap count picks which sub-behavior runs.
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
		.type = REMAPPR_BH_TAP_DANCE, .tapping_term_ms = 200, .sub_count = 2,
	});
	pkg_km.subs = subs;
	pkg_km.num_subs = ARRAY_SIZE(subs);
}

ZTEST(behavior_packages, test_multitap_one_tap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_SEQUENCES);
	start();
	press(0, MS(0));
	release(0, MS(10));
	tick(MS(250));
	zassert_true(cap_key_ever(U_A));
	zassert_false(cap_key_ever(U_B));
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_multitap_two_taps)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_SEQUENCES);
	start();
	press(0, MS(0));
	release(0, MS(10));
	press(0, MS(50));
	release(0, MS(60));
	tick(MS(300));
	zassert_true(cap_key_ever(U_B));
	zassert_false(cap_key_ever(U_A));
	zassert_true(pkg_report_empty());
}
