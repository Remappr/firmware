/*
 * Remappr OLED service (§7, M10c) — renders the DISPLAY_DATA codec onto the
 * device's displays (display parts, <remappr/display_part.h>) over the
 * node-bus downstream CONTROL plane.
 *
 * A DISPLAY_DATA verb (flooded by the main) is decoded and its text latched into
 * the addressed slot's cache; a work item then draws every slot top-to-bottom,
 * a quarter of the panel each, on every display. A node without a display (or
 * native_sim) latches the text and draws nothing.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <zephyr/sys/printk.h>

#include <remappr/oled.h>
#include <remappr/canvas.h>
#include <remappr/display_part.h>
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

/* Every slot a quarter of the canvas high; the large font when every
 * non-empty slot fits it, else the small one. */
static uint8_t oled_scale(const struct remappr_canvas *cv, const uint8_t *tlen, int pitch)
{
	if (pitch < REMAPPR_FONT_CELL_H * 2) {
		return 1U;
	}
	for (int i = 0; i < REMAPPR_DISPLAY_SLOTS; i++) {
		if (remappr_canvas_text_width(tlen[i], 2U) > cv->w) {
			return 1U;
		}
	}
	return 2U;
}

static void oled_draw(struct remappr_canvas *cv,
		      const char text[][REMAPPR_DISPLAY_TEXT_MAX + 1],
		      const uint8_t *flags, const uint8_t *tlen)
{
	const int pitch = cv->h / REMAPPR_DISPLAY_SLOTS;
	const uint8_t scale = oled_scale(cv, tlen, pitch);
	const int pad = (pitch - REMAPPR_FONT_CELL_H * scale) / 2;

	remappr_canvas_clear(cv);
	for (int i = 0; i < REMAPPR_DISPLAY_SLOTS; i++) {
		const int y = i * pitch;

		if (tlen[i] == 0) {
			continue;
		}
		remappr_canvas_text(cv, 0, y + MAX(pad, 0), text[i], tlen[i], scale);
		if (flags[i] & REMAPPR_DISPLAY_FLAG_INVERT) {
			remappr_canvas_invert(cv, 0, y, cv->w, pitch);
		}
	}
}

static void oled_render_work(struct k_work *w)
{
	char text[REMAPPR_DISPLAY_SLOTS][REMAPPR_DISPLAY_TEXT_MAX + 1];
	uint8_t flags[REMAPPR_DISPLAY_SLOTS];
	uint8_t tlen[REMAPPR_DISPLAY_SLOTS];
	int32_t overlay_left;
	bool overlay_on;
	const int last = REMAPPR_DISPLAY_SLOTS - 1;

	ARG_UNUSED(w);

	if (remappr_display_count() == 0U) {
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

	for (uint8_t d = 0; d < remappr_display_count(); d++) {
		struct remappr_canvas *cv = remappr_display_begin(d);

		if (cv == NULL) {
			continue;
		}
		oled_draw(cv, text, flags, tlen);
		const int err = remappr_display_end(d);

		if (err != 0) {
			LOG_WRN("display %u: write failed (%d)", d, err);
		}
	}
}

/* A display's canvas was reset (its rotation changed): draw it again. */
static void oled_redraw(uint8_t d)
{
	ARG_UNUSED(d);
	if (oled_inited) {
		k_work_reschedule(&oled_dwork, K_NO_WAIT);
	}
}

/* ---- battery overlay ------------------------------------------------------ */

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
static void oled_battery_show(const struct remappr_battery_reading *r, bool low, uint32_t ms)
{
	K_SPINLOCK(&oled_lock) {
		/* "Batt 100% +" / "Batt 15% LOW": 12 characters at most, what the
		 * small font fits on a 72 px row. */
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

	remappr_display_set_redraw(oled_redraw);
	LOG_INF("OLED service: %u display(s)", remappr_display_count());

	k_work_init_delayable(&oled_dwork, oled_render_work);
	oled_inited = true;
	k_work_reschedule(&oled_dwork, K_NO_WAIT);
	return 0;
}

/* Started by the module manager when the build has the service (REMAPPR_CAP_DISPLAY)
 * and the personality asks for a display; never by hand from an app. */
REMAPPR_MODULE_DEFINE(oled_module,
		      .name = "oled",
		      .required_caps = REMAPPR_CAP_DISPLAY,
		      .request_bits = REMAPPR_CAP_DISPLAY,
		      .init = remappr_oled_init);
