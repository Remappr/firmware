/*
 * Remappr RGB LED — runtime module adoption (§5/§7/§29, Phase D).
 *
 * Wraps the existing remappr_rgb_led_init() in the uniform module contract so the
 * role/personality + module manager can bring the LED service up only when the
 * board has addressable RGB and the active personality requests it, instead of
 * an app hand-calling the init. The legacy direct-init path (app main.c) is
 * unchanged; remappr_rgb_led_init() is idempotent, so a board that runs both the
 * module manager and a legacy init double-calls harmlessly.
 *
 * Compiled only when the module manager is present (it provides the iterable
 * section + REMAPPR_MODULE_DEFINE); otherwise rgb_led builds exactly as before.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/module_mgr.h>
#include <remappr/rgb_led.h>
#include <remappr/rgb.h>

static int rgb_led_module_init(void)
{
	return remappr_rgb_led_init();
}

static int rgb_led_module_stop(void)
{
	/* Quiesce: drive the strip dark. Idempotent and safe even if the service
	 * never started (state-only, no render work scheduled). */
	const struct remappr_rgb_sync off = {.effect = REMAPPR_RGB_OFF};

	return remappr_rgb_led_set(&off);
}

/* Runs when the board has REMAPPR_CAP_RGB and the personality requests it. */
REMAPPR_MODULE_DEFINE(rgb_led_module,
		      .name = "rgb_led",
		      .required_caps = REMAPPR_CAP_RGB,
		      .request_bits = REMAPPR_CAP_RGB,
		      .init = rgb_led_module_init,
		      .stop = rgb_led_module_stop);
