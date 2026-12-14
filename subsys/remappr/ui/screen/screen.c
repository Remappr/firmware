// Pattern check: Observer (Tier 1) — extended — pulls values from the source list (<remappr/screen_svc.h>) and consumes TBL_DISPLAY through the config-consumer list; widget drawing is a Dispatch Map (Tier 0) by kind.
/*
 * Remappr screen service (display part design §3).
 *
 * The active config's TBL_DISPLAY is checked against the parts present (each
 * page must name a DISPLAY part, its widgets inside the panel, its strings
 * and bitmaps together within CONFIG_REMAPPR_SCREEN_DATA_MAX) and copied
 * here. A copy, not the blob in place: the config store reuses the active
 * blob's buffer while it checks a new one, and the redraw runs on another
 * thread. Each display shows its default page; a display no page names shows
 * the fallback drawer's content. A redraw runs on the system work queue when
 * something changed (each value source calls remappr_screen_changed()), and
 * every CONFIG_REMAPPR_SCREEN_TICK_MS only while a shown page has something
 * that changes with no notice: a clock, or a host value that expires. From
 * SLEEP on there is no periodic redraw; it starts again on waking. The display
 * part writes the panel only when the frame differs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <remappr/canvas.h>
#include <remappr/display_part.h>
#include <remappr/screen.h>
#include <remappr/screen_svc.h>
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#if defined(CONFIG_REMAPPR_CONFIG_BLOB)
#include <remappr/config_blob.h>
#include <remappr/config_consumer.h>
#include <remappr/part_registry.h>
#endif

LOG_MODULE_REGISTER(remappr_screen, CONFIG_REMAPPR_SCREEN_LOG_LEVEL);

#define NO_PAGE 0xFFU

/* The active screens, copied from the config (cfg_lock). The strings, then
 * the bitmaps from bitmaps_at, share one buffer sized for this device. */
static struct {
	uint8_t page_count;
	uint8_t widget_count;
	uint16_t bitmaps_at;
	struct remappr_screen_page pages[REMAPPR_SCREEN_PAGES_MAX];
	struct remappr_screen_widget widgets[REMAPPR_SCREEN_WIDGETS_MAX];
	uint8_t data[CONFIG_REMAPPR_SCREEN_DATA_MAX];
	uint8_t shown[CONFIG_REMAPPR_SCREEN_DISPLAYS_MAX]; /* page per display */
} scr;

static K_MUTEX_DEFINE(cfg_lock);
static struct k_work_delayable redraw_work;
static void (*fallback)(uint8_t d, struct remappr_canvas *cv);
static bool inited;
/* The device is at SLEEP or deeper: no periodic redraw. */
static atomic_t asleep;
/* Uptime of the next periodic redraw (redraw work only), kept on a fixed beat
 * so a seconds clock does not drift and skip a second. */
static int64_t tick_at_ms;

/* ---- values ---------------------------------------------------------------- */

int remappr_screen_read(uint8_t id, struct remappr_screen_value *v)
{
	*v = (struct remappr_screen_value){0};
	STRUCT_SECTION_FOREACH(remappr_screen_source, s) {
		if (id >= s->first && id <= s->last) {
			return s->read(id, v);
		}
	}
	return -ENOENT;
}

/* Value @p id as text into @p out ("--" when there is none). @return length. */
static size_t value_text(uint8_t id, char *out, size_t cap)
{
	struct remappr_screen_value v;

	if (remappr_screen_read(id, &v) != 0) {
		return (size_t)snprintk(out, cap, "--");
	}
	if (v.text_len > 0U) {
		const size_t n = MIN((size_t)v.text_len, cap - 1U);

		memcpy(out, v.text, n);
		out[n] = '\0';
		return n;
	}
	return (size_t)snprintk(out, cap, "%d", v.num);
}

/* Days since 1970-01-01 -> civil date (proleptic Gregorian). */
static void civil(int32_t z, int32_t *y, uint32_t *m, uint32_t *d)
{
	z += 719468;
	const int32_t era = ((z >= 0) ? z : z - 146096) / 146097;
	const uint32_t doe = (uint32_t)(z - era * 146097);
	const uint32_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
	const uint32_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
	const uint32_t mp = (5U * doy + 2U) / 153U;

	*d = doy - (153U * mp + 2U) / 5U + 1U;
	*m = (mp < 10U) ? mp + 3U : mp - 9U;
	*y = (int32_t)yoe + era * 400 + ((*m <= 2U) ? 1 : 0);
}

static size_t clock_text(uint8_t format, char *out, size_t cap)
{
	struct remappr_screen_value v;

	/* No time yet: dashes in the format's own shape. */
	static const char *const none[] = {
		[REMAPPR_SCREEN_CLOCK_HM] = "--:--",
		[REMAPPR_SCREEN_CLOCK_HMS] = "--:--:--",
		[REMAPPR_SCREEN_CLOCK_DATE] = "----------",
	};

	if (remappr_screen_read(REMAPPR_SCREEN_SRC_HOST_TIME, &v) != 0) {
		return (size_t)snprintk(out, cap, "%s", none[MIN(format, REMAPPR_SCREEN_CLOCK_DATE)]);
	}
	const uint32_t t = (uint32_t)v.num; /* local seconds since 1970 */
	const uint32_t s = t % 86400U;

	if (format == REMAPPR_SCREEN_CLOCK_DATE) {
		int32_t y;
		uint32_t m, d;

		civil((int32_t)(t / 86400U), &y, &m, &d);
		return (size_t)snprintk(out, cap, "%04d-%02u-%02u", y, m, d);
	}
	if (format == REMAPPR_SCREEN_CLOCK_HMS) {
		return (size_t)snprintk(out, cap, "%02u:%02u:%02u", s / 3600U, (s / 60U) % 60U,
					s % 60U);
	}
	return (size_t)snprintk(out, cap, "%02u:%02u", s / 3600U, (s / 60U) % 60U);
}

/* ---- widgets ----------------------------------------------------------------- */

/* Text in the widget's box: as many characters as fit, aligned, centred
 * vertically. */
static void boxed_text(struct remappr_canvas *cv, const struct remappr_screen_widget *w,
		       const char *s, size_t len)
{
	const uint8_t scale = (w->font == REMAPPR_SCREEN_FONT_LARGE) ? 2U : 1U;
	const size_t fit = w->w / (REMAPPR_FONT_CELL_W * scale);
	const size_t n = MIN(len, fit);
	const int tw = remappr_canvas_text_width(n, scale);
	const uint8_t align = (w->flags & REMAPPR_SCREEN_W_ALIGN_MASK) >> REMAPPR_SCREEN_W_ALIGN_SHIFT;
	const int dx = (align == REMAPPR_SCREEN_ALIGN_RIGHT)    ? w->w - tw
		       : (align == REMAPPR_SCREEN_ALIGN_CENTRE) ? (w->w - tw) / 2
								: 0;
	const int dy = MAX(0, (w->h - REMAPPR_FONT_CELL_H * scale) / 2);

	remappr_canvas_text(cv, w->x + dx, w->y + dy, s, n, scale);
}

static void draw_text(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	boxed_text(cv, w, (const char *)&scr.data[w->arg], w->arg2);
}

static void draw_value(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	char buf[REMAPPR_SCREEN_TEXT_MAX + 1];

	boxed_text(cv, w, buf, value_text(w->source, buf, sizeof(buf)));
}

static void draw_bar(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	struct remappr_screen_value v;
	const int32_t num = (remappr_screen_read(w->source, &v) == 0) ? v.num : 0;
	const int32_t clamped = CLAMP(num, 0, (int32_t)w->arg2);

	remappr_canvas_frame(cv, w->x, w->y, w->w, w->h);
	remappr_canvas_fill(cv, w->x + 1, w->y + 1, ((w->w - 2) * clamped) / w->arg2, w->h - 2,
			    true);
}

static void draw_image(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	remappr_canvas_bitmap(cv, w->x, w->y, w->arg2 & 0xFFU, w->arg2 >> 8,
			      &scr.data[scr.bitmaps_at + w->arg]);
}

static void draw_clock(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	char buf[16];

	boxed_text(cv, w, buf, clock_text(w->source, buf, sizeof(buf)));
}

static void draw_rect(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	if ((w->flags & REMAPPR_SCREEN_W_FRAME) == 0U) {
		remappr_canvas_fill(cv, w->x, w->y, w->w, w->h, true);
	}
}

/* Kind -> drawer (Dispatch Map); the decoder refused any other kind. */
static void (*const drawers[])(struct remappr_canvas *cv, const struct remappr_screen_widget *w) = {
	[REMAPPR_SCREEN_TEXT] = draw_text,   [REMAPPR_SCREEN_VALUE] = draw_value,
	[REMAPPR_SCREEN_BAR] = draw_bar,     [REMAPPR_SCREEN_IMAGE] = draw_image,
	[REMAPPR_SCREEN_CLOCK] = draw_clock, [REMAPPR_SCREEN_RECT] = draw_rect,
};

static void draw_widget(struct remappr_canvas *cv, const struct remappr_screen_widget *w)
{
	drawers[w->kind](cv, w);
	if (w->flags & REMAPPR_SCREEN_W_FRAME) {
		remappr_canvas_frame(cv, w->x, w->y, w->w, w->h);
	}
	if (w->flags & REMAPPR_SCREEN_W_INVERT) {
		remappr_canvas_invert(cv, w->x, w->y, w->w, w->h);
	}
}

/* The host key widget @p w shows, or 0. */
static uint8_t host_key(const struct remappr_screen_widget *w)
{
	if (w->kind == REMAPPR_SCREEN_CLOCK) {
		return REMAPPR_SCREEN_SRC_HOST_TIME - REMAPPR_SCREEN_SRC_HOST;
	}
	if ((w->kind == REMAPPR_SCREEN_VALUE || w->kind == REMAPPR_SCREEN_BAR) &&
	    w->source > REMAPPR_SCREEN_SRC_HOST) {
		return (uint8_t)(w->source - REMAPPR_SCREEN_SRC_HOST);
	}
	return 0U;
}

/* Does a widget show something that changes with no notice? A clock ticks on
 * and a host value expires when the host stops pushing it; every other value's
 * source calls remappr_screen_changed() itself. */
static bool live(const struct remappr_screen_widget *w)
{
	return host_key(w) != 0U;
}

/* ---- render ------------------------------------------------------------------ */

/* Draw display @p d (cfg_lock held). @return true when its page is live. */
static bool render(uint8_t d)
{
	struct remappr_canvas *cv = remappr_display_begin(d);
	const uint8_t page = (d < CONFIG_REMAPPR_SCREEN_DISPLAYS_MAX) ? scr.shown[d] : NO_PAGE;
	bool is_live = false;

	if (cv == NULL) {
		return false;
	}
	remappr_canvas_clear(cv);
	if (page == NO_PAGE && fallback != NULL) {
		fallback(d, cv);
	}
	if (page != NO_PAGE) {
		const struct remappr_screen_page *p = &scr.pages[page];

		for (uint8_t i = p->first; i < p->first + p->count; i++) {
			draw_widget(cv, &scr.widgets[i]);
			is_live = is_live || live(&scr.widgets[i]);
		}
	}
	const int err = remappr_display_end(d);

	if (err != 0) {
		LOG_WRN("display %u: write failed (%d)", d, err);
	}
	return is_live;
}

/* The next periodic redraw, one period after the last beat. A redraw for a
 * change in between keeps the beat; one after a pause (asleep, no live page)
 * starts a new beat from now. */
static void schedule_tick(void)
{
	const int64_t now = k_uptime_get();

	if (tick_at_ms <= now) {
		tick_at_ms += CONFIG_REMAPPR_SCREEN_TICK_MS;
	}
	if (tick_at_ms <= now) {
		tick_at_ms = now + CONFIG_REMAPPR_SCREEN_TICK_MS;
	}
	(void)k_work_reschedule(&redraw_work, K_MSEC(tick_at_ms - now));
}

static void redraw_handler(struct k_work *work)
{
	bool any_live = false;

	ARG_UNUSED(work);
	k_mutex_lock(&cfg_lock, K_FOREVER);
	for (uint8_t d = 0; d < remappr_display_count(); d++) {
		any_live = render(d) || any_live;
	}
	k_mutex_unlock(&cfg_lock);
	if (any_live && !atomic_get(&asleep)) {
		schedule_tick();
	}
}

void remappr_screen_changed(void)
{
	if (inited) {
		(void)k_work_reschedule(&redraw_work, K_NO_WAIT);
	}
}

void remappr_screen_set_fallback(void (*draw)(uint8_t d, struct remappr_canvas *cv))
{
	fallback = draw;
	remappr_screen_changed();
}

#if defined(CONFIG_REMAPPR_POWER)
/* Asleep the panel is dark or dimmed and nobody reads a clock: stop the
 * periodic redraw (a notified change still draws). Waking draws at once and
 * starts it again. */
static void screen_power_changed(enum remappr_power_level level)
{
	const atomic_val_t deep = (level >= REMAPPR_POWER_SLEEP) ? 1 : 0;

	if (atomic_set(&asleep, deep) != deep && deep == 0) {
		remappr_screen_changed();
	}
}

REMAPPR_POWER_LISTENER_DEFINE(screen_power, screen_power_changed);
#endif

int remappr_screen_host_keys(uint8_t *out, uint8_t cap)
{
	uint8_t n = 0U;

	k_mutex_lock(&cfg_lock, K_FOREVER);
	for (uint8_t i = 0; i < scr.widget_count; i++) {
		const uint8_t key = host_key(&scr.widgets[i]);

		if (key == 0U || memchr(out, key, n) != NULL || n == cap) {
			continue;
		}
		out[n++] = key;
	}
	k_mutex_unlock(&cfg_lock);
	return n;
}

bool remappr_screen_has_page(uint8_t d)
{
	return d < CONFIG_REMAPPR_SCREEN_DISPLAYS_MAX && scr.shown[d] != NO_PAGE;
}

static void on_display_reset(uint8_t d)
{
	ARG_UNUSED(d);
	remappr_screen_changed();
}

static int screen_init(void)
{
	memset(scr.shown, NO_PAGE, sizeof(scr.shown));
	k_work_init_delayable(&redraw_work, redraw_handler);
	remappr_display_set_redraw(on_display_reset);
	inited = true;
	remappr_screen_changed();
	return 0;
}

SYS_INIT(screen_init, APPLICATION, CONFIG_REMAPPR_SCREEN_INIT_PRIORITY);

/* ---- the config's TBL_DISPLAY --------------------------------------------------- */

#if defined(CONFIG_REMAPPR_CONFIG_BLOB)

/* The display part index @p part names, or -ENOENT. */
static int display_of_part(uint8_t part)
{
	const struct remappr_part *p = remappr_part_at(part);

	if (p == NULL || p->desc->cls != REMAPPR_SENSOR_CLASS_DISPLAY) {
		return -ENOENT;
	}
	return remappr_display_of(p->dev);
}

/* Is every widget of page @p p inside display @p d's panel, either way up? */
static bool page_fits(const struct remappr_screen_view *v, const struct remappr_screen_page *p,
		      uint8_t d)
{
	uint16_t pw, ph;

	(void)remappr_display_panel_size(d, &pw, &ph);
	const uint16_t side = MAX(pw, ph);

	for (uint8_t i = p->first; i < p->first + p->count; i++) {
		struct remappr_screen_widget w;

		remappr_screen_view_widget(v, i, &w);
		if ((uint16_t)w.x + w.w > side || (uint16_t)w.y + w.h > side) {
			return false;
		}
	}
	return true;
}

static int screen_check(const uint8_t *blob, size_t len)
{
	struct remappr_screen_view v;
	const int rc = remappr_config_display_view(blob, len, &v);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	if ((size_t)v.strings_len + v.bitmaps_len > sizeof(scr.data)) {
		return REMAPPR_CONFIG_ERR_BUDGET; /* more than this device keeps */
	}
	for (uint8_t i = 0; i < v.page_count; i++) {
		struct remappr_screen_page p;

		remappr_screen_view_page(&v, i, &p);
		const int d = display_of_part(p.part);

		if (d < 0 || d >= CONFIG_REMAPPR_SCREEN_DISPLAYS_MAX) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (!page_fits(&v, &p, (uint8_t)d)) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* Copy a checked view in and pick each display's page (cfg_lock held). */
static void take(const struct remappr_screen_view *v)
{
	scr.page_count = v->page_count;
	scr.widget_count = v->widget_count;
	scr.bitmaps_at = v->strings_len;
	/* An absent table leaves the pools NULL: memcpy from NULL is undefined
	 * even for 0 bytes. */
	if (v->strings_len > 0U) {
		memcpy(scr.data, v->strings, v->strings_len);
	}
	if (v->bitmaps_len > 0U) {
		memcpy(&scr.data[scr.bitmaps_at], v->bitmaps, v->bitmaps_len);
	}
	for (uint8_t i = 0; i < v->widget_count; i++) {
		remappr_screen_view_widget(v, i, &scr.widgets[i]);
	}
	for (uint8_t i = 0; i < v->page_count; i++) {
		remappr_screen_view_page(v, i, &scr.pages[i]);
		const int d = display_of_part(scr.pages[i].part);

		/* The default page, else the first that names the display. */
		if (scr.shown[d] == NO_PAGE || (scr.pages[i].flags & REMAPPR_SCREEN_PAGE_DEFAULT)) {
			scr.shown[d] = i;
		}
	}
}

static void screen_apply(const uint8_t *blob, size_t len)
{
	struct remappr_screen_view v = {0};

	if (blob != NULL && screen_check(blob, len) == REMAPPR_CONFIG_OK) {
		(void)remappr_config_display_view(blob, len, &v);
	}
	k_mutex_lock(&cfg_lock, K_FOREVER);
	memset(scr.shown, NO_PAGE, sizeof(scr.shown));
	take(&v);
	k_mutex_unlock(&cfg_lock);
	LOG_INF("Screens: %u page(s), %u widget(s)", v.page_count, v.widget_count);
	remappr_screen_changed();
}

REMAPPR_CONFIG_CONSUMER_DEFINE(screen_tbl_display, screen_check, screen_apply);

#endif /* CONFIG_REMAPPR_CONFIG_BLOB */
