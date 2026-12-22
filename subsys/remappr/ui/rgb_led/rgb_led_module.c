/*
 * Remappr RGB LED — runtime module adoption (§5/§7/§29, Phase D).
 *
 * Wraps remappr_rgb_led_init() in the uniform module contract so the module
 * manager brings the LED service up only when the build has addressable RGB and
 * the active personality requests it; apps never start it by hand
 * (remappr_modules_start()).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

/* Runs when the board has REMAPPR_CAP_RGB, on any personality but recovery. */
REMAPPR_MODULE_DEFINE(rgb_led_module,
		      .name = "rgb_led",
		      .priority_class = REMAPPR_MODULE_P4,
		      .required_caps = REMAPPR_CAP_RGB,
		      .request_bits = REMAPPR_CAP_RGB,
		      .init = rgb_led_module_init,
		      .stop = rgb_led_module_stop);
