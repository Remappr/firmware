/*
 * Remappr OLED service (§7, M10c) — renders the DISPLAY_DATA codec onto a small
 * OLED via the Zephyr character framebuffer (CFB) over the node-bus downstream
 * CONTROL plane.
 *
 * A DISPLAY_DATA verb (flooded by the main) is decoded and its text latched into
 * the addressed slot's cache; a work item then re-renders every slot top-to-
 * bottom at a fixed row pitch. The chosen `zephyr,display` is optional: a node
 * without one (or native_sim) latches the text but skips the CFB render.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/display/cfb.h>
#include <zephyr/drivers/display.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/atomic.h>

#include <remappr/oled.h>
#include <remappr/module_mgr.h>
#include <remappr/display.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#if defined(CONFIG_REMAPPR_BATTERY_SVC)
#include <remappr/battery_svc.h>
#endif

LOG_MODULE_REGISTER(remappr_oled, CONFIG_REMAPPR_OLED_LOG_LEVEL);

/* Per-slot latched text, written by the control sink / show(), read by render. */
static struct k_spinlock oled_lock;
static char     oled_text[REMAPPR_DISPLAY_SLOTS][REMAPPR_DISPLAY_TEXT_MAX + 1];
static uint8_t  oled_tlen[REMAPPR_DISPLAY_SLOTS];
static uint8_t  oled_flags[REMAPPR_DISPLAY_SLOTS];
static bool     oled_inited;

static struct k_work_delayable oled_dwork;

/* A line the device shows on its own over the bottom slot (the battery), and
 * until when; the render puts the slot back after. */
static char     oled_overlay[REMAPPR_DISPLAY_TEXT_MAX + 1];
static uint32_t oled_overlay_until;
static bool     oled_overlay_on;

/* Output level the power level allows (remappr_oled_set_output_pct), applied
 * by oled_output_work on the same queue as the render. */
static atomic_t oled_output_pct = ATOMIC_INIT(100);
static uint8_t oled_output_shown = 100U;
static struct k_work oled_output_work;

/* Optional display, NULL when absent / not ready (native_sim, stripped node). */
#if DT_HAS_CHOSEN(zephyr_display)
#define OLED_HAVE_DISPLAY 1
static const struct device *oled_disp = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
#else
#define OLED_HAVE_DISPLAY 0
static const struct device *oled_disp;
#endif

/* ---- DISPLAY_DATA control-verb sink (§7) --------------------------------- */

static void oled_latch(const struct remappr_display_data *d)
{
	K_SPINLOCK(&oled_lock) {
		if (d->flags & REMAPPR_DISPLAY_FLAG_CLEAR) {
			/* Clear-first wipes every slot before this one lands. */
			for (int i = 0; i < REMAPPR_DISPLAY_SLOTS; i++) {
				oled_tlen[i] = 0;
				oled_text[i][0] = '\0';
				oled_flags[i] = 0;
			}
		}
		memcpy(oled_text[d->slot], d->text, d->len);
		oled_text[d->slot][d->len] = '\0';
		oled_tlen[d->slot] = d->len;
		oled_flags[d->slot] = d->flags;
	}
}

static void oled_on_control(const struct remappr_ctrl_header *h,
			    const uint8_t *payload, void *user)
{
	struct remappr_display_data d;

	ARG_UNUSED(user);

	/* Registered for REMAPPR_PKT_DISPLAY_DATA only; bounds-check the body. */
	if (payload == NULL ||
	    remappr_display_decode(payload, h->len, &d) != 0) {
		LOG_DBG("DISPLAY_DATA decode rejected");
		return;
	}
	oled_latch(&d);
	k_work_reschedule(&oled_dwork, K_NO_WAIT);
}

/* ---- render -------------------------------------------------------------- */

static void oled_render_work(struct k_work *w)
{
	char text[REMAPPR_DISPLAY_SLOTS][REMAPPR_DISPLAY_TEXT_MAX + 1];
	uint8_t flags[REMAPPR_DISPLAY_SLOTS];
	uint8_t tlen[REMAPPR_DISPLAY_SLOTS];
	int32_t overlay_left;
	bool overlay_on;
	const int last = REMAPPR_DISPLAY_SLOTS - 1;

	ARG_UNUSED(w);

	if (oled_disp == NULL) {
		return; /* envelope/state-only node */
	}

	K_SPINLOCK(&oled_lock) {
		memcpy(text, oled_text, sizeof(text));
		memcpy(flags, oled_flags, sizeof(flags));
		memcpy(tlen, oled_tlen, sizeof(tlen));
		overlay_left = (int32_t)(oled_overlay_until - k_uptime_get_32());
		oled_overlay_on = oled_overlay_on && overlay_left > 0;
		overlay_on = oled_overlay_on;
		if (overlay_on) {
			memcpy(text[last], oled_overlay, sizeof(oled_overlay));
			tlen[last] = (uint8_t)strlen(oled_overlay);
			flags[last] = REMAPPR_DISPLAY_FLAG_INVERT;
		}
	}
	/* Put the slot back once the overlay is over. */
	if (overlay_on) {
		k_work_reschedule(&oled_dwork, K_MSEC(overlay_left));
	}

	cfb_framebuffer_clear(oled_disp, false);
	for (int i = 0; i < REMAPPR_DISPLAY_SLOTS; i++) {
		uint16_t y = (uint16_t)(i * CONFIG_REMAPPR_OLED_ROW_PX);

		if (tlen[i] == 0) {
			continue;
		}
		cfb_print(oled_disp, text[i], 0, y);
		if (flags[i] & REMAPPR_DISPLAY_FLAG_INVERT) {
			cfb_invert_area(oled_disp, 0, y, CONFIG_REMAPPR_OLED_WIDTH_PX,
					CONFIG_REMAPPR_OLED_ROW_PX);
		}
	}
	cfb_framebuffer_finalize(oled_disp);
}

/* ---- battery overlay ------------------------------------------------------ */

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
static void oled_battery_show(const struct remappr_battery_reading *r, bool low, uint32_t ms)
{
	K_SPINLOCK(&oled_lock) {
		/* "Batt 100% +" / "Batt 15% LOW": 12 characters at most, what the
		 * default 10 px font fits on a 128 px row. */
		snprintk(oled_overlay, sizeof(oled_overlay), "Batt %u%%%s", r->soc_percent,
			 r->charging ? " +" : (low ? " LOW" : ""));
		oled_overlay_until = k_uptime_get_32() + ms;
		oled_overlay_on = true;
	}
	if (oled_inited) {
		k_work_reschedule(&oled_dwork, K_NO_WAIT);
	}
}

REMAPPR_BATTERY_LISTENER_DEFINE(oled_battery, .show = oled_battery_show);
#endif

/* ---- output level (sleep) ------------------------------------------------ */

static void oled_output_apply(struct k_work *w)
{
	const uint8_t pct = (uint8_t)atomic_get(&oled_output_pct);

	ARG_UNUSED(w);

	if (oled_disp == NULL || pct == oled_output_shown) {
		return;
	}
	int rc;

	if (pct == 0U) {
		rc = display_blanking_on(oled_disp);
	} else {
		rc = display_set_contrast(oled_disp,
					  (uint8_t)((CONFIG_REMAPPR_OLED_CONTRAST * pct) / 100U));
		if (oled_output_shown == 0U) {
			rc = (rc != 0) ? rc : display_blanking_off(oled_disp);
		}
	}
	LOG_INF("Display output %u%% -> %u%% (%d)", oled_output_shown, pct, rc);
	oled_output_shown = pct;
}

void remappr_oled_set_output_pct(uint8_t pct)
{
	atomic_set(&oled_output_pct, MIN(pct, 100U));
	if (oled_inited) {
		(void)k_work_submit(&oled_output_work);
	}
}

/* ---- public API ---------------------------------------------------------- */

int remappr_oled_show(const struct remappr_display_data *d)
{
	uint8_t body[REMAPPR_CTRL_MAX_PAYLOAD];
	int n;

	if (d == NULL || d->slot >= REMAPPR_DISPLAY_SLOTS) {
		return -EINVAL;
	}
	n = remappr_display_encode(d, body, sizeof(body));
	if (n < 0) {
		return n;
	}
	/* Flood it; send_control self-applies via our own sink (latch + render). */
	return remappr_node_bus_send_control(REMAPPR_PKT_DISPLAY_DATA,
					     REMAPPR_CTRL_BROADCAST, body,
					     (uint16_t)n);
}

int remappr_oled_slot_text(uint8_t slot, char *buf, size_t cap)
{
	int len;

	if (slot >= REMAPPR_DISPLAY_SLOTS || buf == NULL || cap == 0) {
		return -EINVAL;
	}
	K_SPINLOCK(&oled_lock) {
		len = oled_tlen[slot];
		size_t copy = MIN((size_t)len, cap - 1);

		memcpy(buf, oled_text[slot], copy);
		buf[copy] = '\0';
	}
	return len;
}

int remappr_oled_init(void)
{
	if (oled_inited) {
		return 0;
	}

	(void)remappr_node_bus_add_control_handler(REMAPPR_PKT_DISPLAY_DATA,
						   oled_on_control, NULL);

#if OLED_HAVE_DISPLAY
	if (!device_is_ready(oled_disp)) {
		LOG_WRN("chosen zephyr,display not ready — render disabled");
		oled_disp = NULL;
	} else if (cfb_framebuffer_init(oled_disp) != 0) {
		LOG_WRN("CFB init failed — render disabled");
		oled_disp = NULL;
	} else {
		display_blanking_off(oled_disp);
		cfb_framebuffer_set_font(oled_disp, 0);
		cfb_framebuffer_clear(oled_disp, true);
		LOG_INF("OLED %s ready", oled_disp->name);
	}
#else
	LOG_INF("no chosen zephyr,display — state-only (render disabled)");
#endif

	k_work_init_delayable(&oled_dwork, oled_render_work);
	k_work_init(&oled_output_work, oled_output_apply);
	oled_inited = true;
	/* A level set before the service came up. */
	(void)k_work_submit(&oled_output_work);
	return 0;
}

/* Started by the module manager when the build has the service (REMAPPR_CAP_DISPLAY)
 * and the personality asks for a display; never by hand from an app. */
REMAPPR_MODULE_DEFINE(oled_module,
		      .name = "oled",
		      .required_caps = REMAPPR_CAP_DISPLAY,
		      .request_bits = REMAPPR_CAP_DISPLAY,
		      .init = remappr_oled_init);
