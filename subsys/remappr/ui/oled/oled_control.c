// Pattern check: Observer (Tier 1) — applied — the OLED service registers itself as a control contributor (subsys/remappr/control/include/remappr/control_contributor.h)
/*
 * Remappr OLED service — SET_DISPLAY (§18), on any image with the service.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/sys/util.h>

#include <remappr/control_contributor.h>
#include <remappr/display.h>
#include <remappr/oled.h>

/* Decode the raw DISPLAY_DATA body and push it cluster-wide (§7 flood +
 * self-apply). A bad slot / oversized text -> ERR_INVALID. */
static int set_display(void *user, const uint8_t *body, uint16_t len)
{
	ARG_UNUSED(user);

	struct remappr_display_data d;

	if (remappr_display_decode(body, len, &d) != 0) {
		return -1;
	}
	return remappr_oled_show(&d);
}

static void oled_control_wire(struct remappr_control *c)
{
	remappr_control_set_display_handler(c, set_display, NULL);
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(remappr_oled, oled_control_wire);
