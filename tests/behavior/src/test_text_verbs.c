/*
 * Text-verb suite (§5.2-E): &unicode fires the unicode sink with a codepoint;
 * &autocorrect toggles the engine flag and fires the autocorrect sink. (&type is
 * a macro-lowered composite — its string→steps conversion is covered by the
 * keymap_parse suite, and playback by the macro suite.)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static uint32_t g_uni_cp;
static int g_uni_calls;

static void uni_cb(void *user, uint32_t cp)
{
	(void)user;
	g_uni_cp = cp;
	g_uni_calls++;
}

static bool g_ac_enabled;
static int g_ac_calls;

static void ac_cb(void *user, bool enabled)
{
	(void)user;
	g_ac_enabled = enabled;
	g_ac_calls++;
}

static struct remappr_behavior tv_cells[2];
static struct remappr_keymap tv_km;

static void build_text_verbs(void)
{
	memset(tv_cells, 0, sizeof(tv_cells));
	tv_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_UNICODE,
						.tap = 0x20AC}; /* euro sign */
	tv_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_AUTOCORRECT,
						.tap = REMAPPR_LOCK_TOGGLE};
	tv_km = (struct remappr_keymap){
		.cells = tv_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	g_uni_cp = 0;
	g_uni_calls = 0;
	g_ac_enabled = false;
	g_ac_calls = 0;
	eng_start(&tv_km);
	remappr_engine_set_unicode_cb(&g_eng, uni_cb, NULL);
	remappr_engine_set_autocorrect_cb(&g_eng, ac_cb, NULL);
}

ZTEST(text_verbs, test_unicode_fires_codepoint)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_UNICODE);
	build_text_verbs();

	press(0, MS(0));
	zassert_equal(g_uni_calls, 1, "unicode sink fired once on press");
	zassert_equal(g_uni_cp, 0x20AC, "euro-sign codepoint forwarded");
	release(0, MS(10));
}

ZTEST(text_verbs, test_autocorrect_toggles)
{
	build_text_verbs();

	press(1, MS(0)); /* toggle on */
	release(1, MS(10));
	zassert_equal(g_ac_calls, 1, "autocorrect sink fired");
	zassert_true(g_ac_enabled, "autocorrect enabled");

	press(1, MS(20)); /* toggle off */
	release(1, MS(30));
	zassert_equal(g_ac_calls, 2, "fired again");
	zassert_false(g_ac_enabled, "autocorrect disabled");
}

ZTEST_SUITE(text_verbs, NULL, NULL, NULL, NULL, NULL);
