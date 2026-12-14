/*
 * &leader: the next keys form a sequence that fires its output.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static const uint8_t sequence[] = {U_X};
static const struct remappr_leader_seq leaders[] = {
	{.usages = sequence, .num_usages = 1,
	 .output = {.type = REMAPPR_BH_KEY, .tap = U_A}},
};

static void start(void)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_LEADER});
	pkg_km.leaders = leaders;
	pkg_km.num_leaders = ARRAY_SIZE(leaders);
}

ZTEST(behavior_packages, test_leader_sequence_fires)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_SEQUENCES);
	start();
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20));
	release(1, MS(30));
	zassert_true(cap_key_ever(U_A));
	zassert_false(cap_key_ever(U_X));
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_leader_window_lapses)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_SEQUENCES);
	start();
	press(0, MS(0));
	release(0, MS(10));
	tick(MS(250));
	press(1, MS(260));
	release(1, MS(270));
	zassert_true(cap_key_ever(U_X));
	zassert_false(cap_key_ever(U_A));
	zassert_true(pkg_report_empty());
}
