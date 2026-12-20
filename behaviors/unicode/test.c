/*
 * &unicode: reports its codepoint on press.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static uint32_t codepoint;
static int calls;

static void on_unicode(void *user, uint32_t cp)
{
	ARG_UNUSED(user);
	codepoint = cp;
	calls++;
}

ZTEST(behavior_packages, test_unicode_reports_codepoint)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_UNICODE);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_UNICODE, .tap = 0x00E9});
	calls = 0;
	remappr_engine_set_unicode_cb(&g_eng, on_unicode, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(calls, 1);
	zassert_equal(codepoint, 0x00E9);
	zassert_true(pkg_report_empty()); /* mode NONE types nothing */
}

/* The config's unicode mode (TBL_LAYER tail v4, device JSON v2 F2) is the one
 * the engine starts on and returns to on every keymap swap; a mode set live
 * holds only until the next swap, where the node re-applies its stored one. */
ZTEST(behavior_packages, test_unicode_mode_from_keymap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_UNICODE);
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_UNICODE, .tap = 0x00E9});
	zassert_equal(remappr_engine_unicode_mode(&g_eng), REMAPPR_UNICODE_NONE);

	pkg_km.unicode_mode = REMAPPR_UNICODE_LINUX;
	remappr_engine_set_keymap(&g_eng, &pkg_km);
	zassert_equal(remappr_engine_unicode_mode(&g_eng), REMAPPR_UNICODE_LINUX);

	remappr_engine_set_unicode_mode(&g_eng, REMAPPR_UNICODE_MACOS);
	zassert_equal(remappr_engine_unicode_mode(&g_eng), REMAPPR_UNICODE_MACOS);
	remappr_engine_set_keymap(&g_eng, &pkg_km);
	zassert_equal(remappr_engine_unicode_mode(&g_eng), REMAPPR_UNICODE_LINUX);
}
