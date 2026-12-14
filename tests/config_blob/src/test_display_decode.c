/*
 * TBL_DISPLAY (display part design §3) on native_sim: an absent table shows
 * nothing, pages and widgets read back, and every malformed table is refused.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include "display_builder.h"

static struct bb b;

static const uint8_t one_page[][4] = {{2, 0, 3, REMAPPR_SCREEN_PAGE_DEFAULT}};
static const uint8_t img[] = {0xFF, 0x81};

static struct tw good[] = {
	{.kind = REMAPPR_SCREEN_TEXT, .x = 0, .y = 0, .w = 60, .h = 8, .arg = 0, .arg2 = 2},
	{.kind = REMAPPR_SCREEN_VALUE, .flags = 1U << REMAPPR_SCREEN_W_ALIGN_SHIFT, .x = 0,
	 .y = 8, .w = 60, .h = 16, .font = REMAPPR_SCREEN_FONT_LARGE,
	 .source = REMAPPR_SCREEN_SRC_BATTERY},
	{.kind = REMAPPR_SCREEN_IMAGE, .x = 64, .y = 0, .w = 8, .h = 2, .arg = 0,
	 .arg2 = 8 | (2 << 8)},
};

static int view(const struct tdisplay *d, struct remappr_screen_view *v)
{
	bb_init(&b);
	if (d != NULL) {
		bb_display(&b, d);
	}
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_display_view(b.buf, b.len, v);
}

static struct tdisplay base(void)
{
	return (struct tdisplay){
		.ver = 1, .pages = one_page, .page_count = 1, .widgets = good, .widget_count = 3,
		.strings = "Hi", .strings_len = 2, .bitmaps = img, .bitmaps_len = sizeof(img),
	};
}

ZTEST(display_decode, test_absent)
{
	struct remappr_screen_view v = {.page_count = 9};

	zassert_equal(view(NULL, &v), REMAPPR_CONFIG_OK);
	zassert_equal(v.page_count, 0);
	zassert_equal(v.widget_count, 0);
}

ZTEST(display_decode, test_reads_back)
{
	const struct tdisplay d = base();
	struct remappr_screen_view v;
	struct remappr_screen_page p;
	struct remappr_screen_widget w;

	zassert_equal(view(&d, &v), REMAPPR_CONFIG_OK);
	zassert_equal(v.page_count, 1);
	zassert_equal(v.widget_count, 3);
	remappr_screen_view_page(&v, 0, &p);
	zassert_equal(p.part, 2);
	zassert_equal(p.count, 3);
	zassert_equal(p.flags, REMAPPR_SCREEN_PAGE_DEFAULT);
	remappr_screen_view_widget(&v, 1, &w);
	zassert_equal(w.kind, REMAPPR_SCREEN_VALUE);
	zassert_equal(w.source, REMAPPR_SCREEN_SRC_BATTERY);
	zassert_equal(w.font, REMAPPR_SCREEN_FONT_LARGE);
	zassert_equal(w.h, 16);
	remappr_screen_view_widget(&v, 2, &w);
	zassert_equal(w.arg2, 8 | (2 << 8));
	zassert_mem_equal(v.strings, "Hi", 2);
	zassert_equal(v.bitmaps[1], 0x81);
}

ZTEST(display_decode, test_refused)
{
	struct remappr_screen_view v;
	struct tdisplay d = base();
	struct tw bad[3];

	d.ver = 2;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_TABLE_VER);

	d = base();
	static const uint8_t past[][4] = {{0, 2, 2, 0}};

	d.pages = past;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_REFERENCE, "page runs past the widgets");

	memcpy(bad, good, sizeof(bad));
	d = base();
	d.widgets = bad;
	bad[0].arg2 = 3;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_REFERENCE, "text past the pool");

	memcpy(bad, good, sizeof(bad));
	bad[2].arg2 = 8 | (3 << 8);
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_REFERENCE, "image past the pool");

	memcpy(bad, good, sizeof(bad));
	bad[1].kind = 9;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_BOUNDS, "unknown kind");

	memcpy(bad, good, sizeof(bad));
	bad[1].w = 0;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_BOUNDS, "empty box");

	memcpy(bad, good, sizeof(bad));
	bad[1].font = 2;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_BOUNDS, "no such font");

	memcpy(bad, good, sizeof(bad));
	bad[1].kind = REMAPPR_SCREEN_CLOCK;
	bad[1].source = 3;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_REFERENCE, "no such clock format");

	memcpy(bad, good, sizeof(bad));
	bad[1].kind = REMAPPR_SCREEN_BAR;
	bad[1].arg2 = 0;
	zassert_equal(view(&d, &v), REMAPPR_CONFIG_ERR_REFERENCE, "bar fills at 0");
}

ZTEST(display_decode, test_truncated)
{
	struct remappr_screen_view v;
	struct tdisplay d = base();

	/* Claims more string bytes than the table carries. */
	bb_init(&b);
	bb_display(&b, &d);
	b.buf[b.tlen_off + 4 + 2] = 200; /* strings_len low byte */
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_display_view(b.buf, b.len, &v),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_equal(v.page_count, 0);
}

ZTEST_SUITE(display_decode, NULL, NULL, NULL, NULL, NULL);
