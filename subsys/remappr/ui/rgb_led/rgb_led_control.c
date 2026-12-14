// Pattern check: Observer (Tier 1) — applied — the RGB service registers itself as a control contributor (subsys/remappr/control/include/remappr/control_contributor.h)
/*
 * Remappr RGB LED service — SET_RGB (§7/§18), on any image with the service.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/sys/util.h>

#include <remappr/control_contributor.h>
#include <remappr/rgb_led.h>

/* The app sends only the effect state — the firmware owns the epoch clock — so
 * hand it straight to the service, which bounds-checks the effect id, stamps
 * (or preserves) the cluster epoch and floods the state downstream. An unknown
 * effect returns -EINVAL, which the core maps to ERR_INVALID. */
static int set_rgb(void *user, uint8_t effect, uint8_t hue, uint8_t sat, uint8_t val,
		   uint8_t speed)
{
	ARG_UNUSED(user);

	const struct remappr_rgb_sync s = {
		.effect = effect,
		.hue = hue,
		.sat = sat,
		.val = val,
		.speed = speed,
	};

	return remappr_rgb_led_set(&s);
}

static void rgb_control_wire(struct remappr_control *c)
{
	remappr_control_set_rgb_handler(c, set_rgb, NULL);
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(remappr_rgb_led, rgb_control_wire);
