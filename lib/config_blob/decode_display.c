/*
 * Remappr config blob — TBL_DISPLAY view (display part design §3): what each
 * display shows, checked in place and read entry by entry (layout in
 * include/remappr/screen.h). Pure C, bounds-checked, unit-tested on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — table decoder mirroring decode_sensor.c; per-kind widget checks are a small Dispatch Map (Tier 0).

#include <stdbool.h>

#include <remappr/byte_order.h>
#include <remappr/config_blob.h>
#include <remappr/screen.h>

#define TBL_VERSION 1U

void remappr_screen_view_page(const struct remappr_screen_view *v, uint8_t i,
			      struct remappr_screen_page *out)
{
	const uint8_t *p = &v->pages[(size_t)i * REMAPPR_SCREEN_TBL_PAGE_LEN];

	*out = (struct remappr_screen_page){
		.part = p[0], .first = p[1], .count = p[2], .flags = p[3],
	};
}

void remappr_screen_view_widget(const struct remappr_screen_view *v, uint8_t i,
				struct remappr_screen_widget *out)
{
	const uint8_t *w = &v->widgets[(size_t)i * REMAPPR_SCREEN_TBL_WIDGET_LEN];

	*out = (struct remappr_screen_widget){
		.kind = w[0], .flags = w[1], .x = w[2], .y = w[3], .w = w[4], .h = w[5],
		.font = w[6], .source = w[7], .arg = rd_u16(&w[8]), .arg2 = rd_u16(&w[10]),
	};
}

/* ---- per-kind checks (the pools a widget reads) ------------------------------ */

static bool text_ok(const struct remappr_screen_view *v, const struct remappr_screen_widget *w)
{
	return (uint32_t)w->arg + w->arg2 <= v->strings_len;
}

static bool image_ok(const struct remappr_screen_view *v, const struct remappr_screen_widget *w)
{
	const uint32_t iw = w->arg2 & 0xFFU;
	const uint32_t ih = w->arg2 >> 8;

	return iw > 0U && ih > 0U && (uint32_t)w->arg + ((iw + 7U) / 8U) * ih <= v->bitmaps_len;
}

static bool bar_ok(const struct remappr_screen_view *v, const struct remappr_screen_widget *w)
{
	(void)v;
	return w->arg2 > 0U;
}

static bool clock_ok(const struct remappr_screen_view *v, const struct remappr_screen_widget *w)
{
	(void)v;
	return w->source <= REMAPPR_SCREEN_CLOCK_DATE;
}

static bool any_ok(const struct remappr_screen_view *v, const struct remappr_screen_widget *w)
{
	(void)v;
	(void)w;
	return true;
}

/* Kind -> its check (Dispatch Map); a kind not listed is refused. A VALUE's
 * source is not checked: one no service provides draws "--". */
static bool (*const kind_ok[])(const struct remappr_screen_view *v,
			       const struct remappr_screen_widget *w) = {
	[REMAPPR_SCREEN_TEXT] = text_ok,
	[REMAPPR_SCREEN_VALUE] = any_ok,
	[REMAPPR_SCREEN_BAR] = bar_ok,
	[REMAPPR_SCREEN_IMAGE] = image_ok,
	[REMAPPR_SCREEN_CLOCK] = clock_ok,
	[REMAPPR_SCREEN_RECT] = any_ok,
};

static int check_widget(const struct remappr_screen_view *v, const struct remappr_screen_widget *w)
{
	if (w->kind >= sizeof(kind_ok) / sizeof(kind_ok[0]) || kind_ok[w->kind] == NULL) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (w->w == 0U || w->h == 0U || w->font > REMAPPR_SCREEN_FONT_LARGE ||
	    ((w->flags & REMAPPR_SCREEN_W_ALIGN_MASK) >> REMAPPR_SCREEN_W_ALIGN_SHIFT) >
		    REMAPPR_SCREEN_ALIGN_RIGHT) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return kind_ok[w->kind](v, w) ? REMAPPR_CONFIG_OK : REMAPPR_CONFIG_ERR_REFERENCE;
}

static int check_entries(const struct remappr_screen_view *v)
{
	for (uint8_t i = 0; i < v->page_count; i++) {
		struct remappr_screen_page p;

		remappr_screen_view_page(v, i, &p);
		if ((uint32_t)p.first + p.count > v->widget_count) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	for (uint8_t i = 0; i < v->widget_count; i++) {
		struct remappr_screen_widget w;

		remappr_screen_view_widget(v, i, &w);
		const int rc = check_widget(v, &w);

		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_display_view(const uint8_t *buf, size_t len, struct remappr_screen_view *v)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*v = (struct remappr_screen_view){0};
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_DISPLAY, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent = nothing configured */
	}
	if (ver != TBL_VERSION) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_SCREEN_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	const uint8_t pages = data[0];
	const uint8_t widgets = data[1];
	const uint16_t strings = rd_u16(&data[2]);
	const uint16_t bitmaps = rd_u16(&data[4]);
	const uint32_t need = REMAPPR_SCREEN_TBL_HDR_LEN + pages * REMAPPR_SCREEN_TBL_PAGE_LEN +
			      widgets * REMAPPR_SCREEN_TBL_WIDGET_LEN + strings + bitmaps;

	if (need > dlen) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (pages > REMAPPR_SCREEN_PAGES_MAX || widgets > REMAPPR_SCREEN_WIDGETS_MAX ||
	    strings > REMAPPR_SCREEN_STRINGS_MAX || bitmaps > REMAPPR_SCREEN_BITMAPS_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	const uint8_t *at = &data[REMAPPR_SCREEN_TBL_HDR_LEN];

	v->page_count = pages;
	v->widget_count = widgets;
	v->strings_len = strings;
	v->bitmaps_len = bitmaps;
	v->pages = at;
	v->widgets = at + pages * REMAPPR_SCREEN_TBL_PAGE_LEN;
	v->strings = v->widgets + widgets * REMAPPR_SCREEN_TBL_WIDGET_LEN;
	v->bitmaps = v->strings + strings;

	const int rc = check_entries(v);

	if (rc != REMAPPR_CONFIG_OK) {
		*v = (struct remappr_screen_view){0};
	}
	return rc;
}
