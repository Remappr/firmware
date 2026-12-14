/*
 * Output + lighting behavior suite (§44.3): REMAPPR_BH_OUTPUT (connectivity)
 * and REMAPPR_BH_LIGHTING (RGB / backlight verbs) are momentary actions fired
 * on press through their engine callbacks. The app maps them onto USB/BLE and
 * the lighting driver. No callback => no-op.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* ---- output ------------------------------------------------------------- */

static enum remappr_output_action g_out_action;
static uint8_t g_out_profile;
static uint8_t g_out_count;

static void out_cb(void *user, enum remappr_output_action action,
		   uint8_t profile)
{
	ARG_UNUSED(user);
	g_out_action = action;
	g_out_profile = profile;
	g_out_count++;
}

/* pos0 = BLE select profile 2, pos1 = USB (no profile). */
static struct remappr_behavior ou_cells[2];
static struct remappr_keymap ou_km;

static void build_output(bool with_cb)
{
	memset(ou_cells, 0, sizeof(ou_cells));
	ou_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_OUTPUT,
						.tap = REMAPPR_OUT_BLE,
						.hold = 2};
	ou_cells[1] = (struct remappr_behavior){
		.type = REMAPPR_BH_OUTPUT, .tap = REMAPPR_OUT_USB,
		.hold = REMAPPR_OUTPUT_NO_PROFILE};
	ou_km = (struct remappr_keymap){
		.cells = ou_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	g_out_count = 0;
	eng_start(&ou_km);
	if (with_cb) {
		remappr_engine_set_output_cb(&g_eng, out_cb, NULL);
	}
}

ZTEST(output_lighting, test_output_action_and_profile)
{
	build_output(true);

	press(0, MS(0)); /* BLE profile 2 */
	zassert_equal(g_out_count, 1, "fired on press");
	zassert_equal(g_out_action, REMAPPR_OUT_BLE, "BLE action");
	zassert_equal(g_out_profile, 2, "profile 2");
	release(0, MS(10));
	zassert_equal(g_out_count, 1, "release does not re-fire");

	press(1, MS(20)); /* USB, no profile */
	zassert_equal(g_out_action, REMAPPR_OUT_USB, "USB action");
	zassert_equal(g_out_profile, REMAPPR_OUTPUT_NO_PROFILE, "no profile");
	release(1, MS(30));
}

ZTEST(output_lighting, test_output_no_callback_is_noop)
{
	build_output(false);

	press(0, MS(0)); /* must not crash */
	release(0, MS(10));
	zassert_equal(g_out_count, 0, "no callback => no action");
}

/* ---- lighting ----------------------------------------------------------- */

static struct remappr_lighting_event g_light;
static uint8_t g_light_count;

static void light_cb(void *user, const struct remappr_lighting_event *ev)
{
	ARG_UNUSED(user);
	g_light = *ev;
	g_light_count++;
}

/* pos0 = underglow color(h=200,s=80,v=90), pos1 = backlight toggle. */
static struct remappr_behavior li_cells[2];
static struct remappr_keymap li_km;

static void build_lighting(void)
{
	memset(li_cells, 0, sizeof(li_cells));
	li_cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_LIGHTING,
		.tap = REMAPPR_LIGHT_COLOR,
		.hold = REMAPPR_LIGHT_UNDERGLOW,
		.tapping_term_ms = 200, /* hue */
		.quick_tap_ms = 80,     /* saturation */
		.require_prior_idle_ms = 90, /* brightness */
	};
	li_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_LIGHTING,
						.tap = REMAPPR_LIGHT_TOGGLE,
						.hold = REMAPPR_LIGHT_BACKLIGHT};
	li_km = (struct remappr_keymap){
		.cells = li_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	g_light_count = 0;
	eng_start(&li_km);
	remappr_engine_set_lighting_cb(&g_eng, light_cb, NULL);
}

ZTEST(output_lighting, test_lighting_color_carries_hsv)
{
	build_lighting();

	press(0, MS(0)); /* underglow color */
	zassert_equal(g_light_count, 1, "fired on press");
	zassert_equal(g_light.action, REMAPPR_LIGHT_COLOR, "color action");
	zassert_equal(g_light.target, REMAPPR_LIGHT_UNDERGLOW, "underglow");
	zassert_equal(g_light.hue, 200, "hue");
	zassert_equal(g_light.sat, 80, "saturation");
	zassert_equal(g_light.val, 90, "brightness");
	release(0, MS(10));
}

ZTEST(output_lighting, test_lighting_bare_verb)
{
	build_lighting();

	press(1, MS(0)); /* backlight toggle */
	zassert_equal(g_light.action, REMAPPR_LIGHT_TOGGLE, "toggle action");
	zassert_equal(g_light.target, REMAPPR_LIGHT_BACKLIGHT, "backlight");
	release(1, MS(10));
}

ZTEST_SUITE(output_lighting, NULL, NULL, NULL, NULL, NULL);
