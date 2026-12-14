/*
 * &capsword: shifts letters and exits when idle.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_capsword_shifts_then_times_out)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_CAPS_WORD});
	pkg_km.caps_word_idle_ms = 100;
	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10));
	zassert_true(cap_mods_ever(0x02));
	release(1, MS(20));
	zassert_true(g_eng.caps_word_active);
	tick(MS(500));
	zassert_false(g_eng.caps_word_active);
}
