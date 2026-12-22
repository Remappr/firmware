/*
 * Role manager glue test (§5/§29, Phase D): remappr_role_mgr_apply() resolves a
 * declared personality against the board's capabilities and then drives the
 * link-time module registry — enabling the modules the resolution requests and
 * stopping the rest. Exercises lib/role_mgr + subsys/role_mgr + module_mgr
 * end-to-end on native_sim with synthetic modules.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/role_mgr_svc.h>
#include <remappr/module_mgr.h>
#include <zephyr/ztest.h>

static int core_init, core_start;
static int rgb_init, rgb_start, rgb_stop;

static int core_init_fn(void)  { core_init++;  return 0; }
static int core_start_fn(void) { core_start++; return 0; }
static int rgb_init_fn(void)   { rgb_init++;   return 0; }
static int rgb_start_fn(void)  { rgb_start++;  return 0; }
static int rgb_stop_fn(void)   { rgb_stop++;   return 0; }

/* Always-on core service (no caps, no request bits). */
REMAPPR_MODULE_DEFINE(t_core, .name = "t_core",
		      .init = core_init_fn, .start = core_start_fn);

/* Needs RGB hardware AND an RGB request — the keyboard personality's default. */
REMAPPR_MODULE_DEFINE(t_rgb, .name = "t_rgb",
		      .required_caps = REMAPPR_CAP_RGB,
		      .request_bits = REMAPPR_CAP_RGB,
		      .init = rgb_init_fn, .start = rgb_start_fn, .stop = rgb_stop_fn);

static int oled_init, oled_stop;

static int oled_init_fn(void) { oled_init++; return 0; }
static int oled_stop_fn(void) { oled_stop++; return 0; }

/* A display service: once a keyboard-only default. */
REMAPPR_MODULE_DEFINE(t_oled, .name = "t_oled",
		      .required_caps = REMAPPR_CAP_DISPLAY,
		      .request_bits = REMAPPR_CAP_DISPLAY,
		      .init = oled_init_fn, .stop = oled_stop_fn);

static void reset(void)
{
	oled_init = oled_stop = 0;
	core_init = core_start = 0;
	rgb_init = rgb_start = rgb_stop = 0;
}

ZTEST(role_mgr_svc, test_keyboard_on_rgb_board_runs_rgb_module)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_USB_HID |
						     REMAPPR_CAP_RGB};
	struct remappr_role_output out;

	reset();
	int rc = remappr_role_mgr_apply(&board, REMAPPR_PERSONALITY_KEYBOARD_NODE,
					0, &out);

	zassert_equal(rc, 0);
	zassert_false(out.fallback);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_true((out.enabled_modules & REMAPPR_CAP_RGB) != 0U);
	zassert_equal(core_init, 1);
	zassert_equal(core_start, 1);
	zassert_equal(rgb_init, 1);   /* board has RGB + keyboard requests it */
	zassert_equal(rgb_start, 1);
	zassert_equal(rgb_stop, 0);
}

ZTEST(role_mgr_svc, test_keyboard_without_rgb_stops_rgb_module)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_USB_HID};
	struct remappr_role_output out;

	reset();
	int rc = remappr_role_mgr_apply(&board, REMAPPR_PERSONALITY_KEYBOARD_NODE,
					0, &out);

	zassert_equal(rc, 0);
	zassert_false(out.fallback);
	zassert_equal(out.enabled_modules & REMAPPR_CAP_RGB, 0U); /* trimmed away */
	zassert_equal(core_init, 1);
	zassert_equal(rgb_init, 0);   /* board lacks RGB → not started */
	zassert_equal(rgb_stop, 1);   /* and stopped */
}

ZTEST(role_mgr_svc, test_mouse_with_a_display_starts_it)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_POINTER |
						     REMAPPR_CAP_DISPLAY};
	struct remappr_role_output out;

	reset();
	zassert_equal(remappr_role_mgr_apply(&board, REMAPPR_PERSONALITY_MOUSE_NODE, 0, &out), 0);
	zassert_equal(oled_init, 1);
	zassert_equal(oled_stop, 0);
	zassert_equal(rgb_init, 0);

	reset();
	zassert_equal(remappr_role_mgr_apply(&board, REMAPPR_PERSONALITY_RECOVERY, 0, &out), 0);
	zassert_equal(oled_init, 0, "recovery starts no optional module");
	zassert_equal(oled_stop, 1);
	zassert_equal(core_init, 1);
}

ZTEST(role_mgr_svc, test_unknown_personality_runs_only_always_on)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_USB_HID |
						     REMAPPR_CAP_RGB};
	struct remappr_role_output out;

	reset();
	int rc = remappr_role_mgr_apply(&board, REMAPPR_PERSONALITY_UNKNOWN, 0,
					&out);

	zassert_equal(rc, 0);
	zassert_true(out.fallback);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_equal(out.enabled_modules, 0U);
	zassert_equal(core_init, 1);  /* always-on still runs */
	zassert_equal(core_start, 1);
	zassert_equal(rgb_init, 0);   /* not requested → not started */
	zassert_equal(rgb_stop, 1);
}

/* The app entry point: the board is what this image has (devicetree + build +
 * parts). This native_sim build has no RGB service, so the RGB module stays off
 * even though the keyboard asks for it, and the core still runs. */
ZTEST(role_mgr_svc, test_modules_start_uses_runtime_caps)
{
	reset();
	zassert_equal(remappr_modules_start(REMAPPR_PERSONALITY_KEYBOARD_NODE), 0);
	zassert_equal(core_init, 1);
	zassert_equal(core_start, 1);
	zassert_equal(rgb_init, 0);
	zassert_equal(rgb_stop, 1);
}

ZTEST_SUITE(role_mgr_svc, NULL, NULL, NULL, NULL, NULL);
