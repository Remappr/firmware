/*
 * &recordmacro: a press starts recording into a slot and the next stops it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

ZTEST(behavior_packages, test_recordmacro_captures_until_stopped)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_MACRO_RECORD});
	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10));
	release(1, MS(15));
	press(0, MS(20));
	release(0, MS(25));
	press(1, MS(30));
	release(1, MS(35));
#if REMAPPR_BEHAVIOR_HAS_MACROS
	zassert_false(g_eng.rec_active);
	zassert_equal(g_eng.dyn_len[0], 1);
#endif
	zassert_true(pkg_report_empty());
}

ZTEST(behavior_packages, test_recordmacro_stops_on_config_flush)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_MACRO_RECORD});
	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10));
	release(1, MS(15));
	remappr_engine_quiesce(&g_eng);
	press(1, MS(30));
	release(1, MS(35));
#if REMAPPR_BEHAVIOR_HAS_MACROS
	zassert_false(g_eng.rec_active);
	zassert_equal(g_eng.dyn_len[0], 1); /* the step before the flush stays */
#endif
	zassert_true(pkg_report_empty());
}
