/*
 * Screen service (display part design §3) on two dummy panels: TBL_DISPLAY is
 * checked against the parts, its pages drawn from the value sources and the
 * bitmap pool (images checked bit for bit), and a display no page names shows
 * the fallback.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/config_consumer.h>
#include <remappr/display_part.h>
#include <remappr/part_registry.h>
#include <remappr/screen_svc.h>

#include "display_builder.h"
#include "render_check.h"

#define PANEL_A DEVICE_DT_GET(DT_NODELABEL(panel_a)) /* 128x64, display 0 */

static struct bb b;
static int32_t battery = 42;

static int test_read(uint8_t id, struct remappr_screen_value *v)
{
	ARG_UNUSED(id);
	v->num = battery;
	return 0;
}

REMAPPR_SCREEN_SOURCE_DEFINE(test_battery, REMAPPR_SCREEN_SRC_BATTERY, REMAPPR_SCREEN_SRC_BATTERY,
			     test_read);

static void fallback(uint8_t d, struct remappr_canvas *cv)
{
	ARG_UNUSED(d);
	remappr_canvas_set(cv, 0, 0, true);
}

static uint8_t part_of_panel_a(void)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (remappr_part_at(i)->dev == PANEL_A) {
			return i;
		}
	}
	ztest_test_fail();
	return 0;
}

/* Build a blob with @p d; its bytes are b.buf[0..b.len). */
static void blob(const struct tdisplay *d)
{
	bb_init(&b);
	bb_display(&b, d);
	bb_finalize(&b, 1, 1, 1);
}

static int check(const struct tdisplay *d)
{
	blob(d);
	return remappr_config_consumers_check(b.buf, b.len);
}

static void apply(const struct tdisplay *d)
{
	blob(d);
	remappr_config_consumers_apply(b.buf, b.len);
}

/* Let the redraw run, then read display @p d's pixel. */
static bool pixel(uint8_t d, int x, int y)
{
	k_sleep(K_MSEC(20));
	struct remappr_canvas *cv = remappr_display_begin(d);
	const bool on = remappr_canvas_get(cv, x, y);

	(void)remappr_display_end(d);
	return on;
}

static void *setup(void)
{
	zassert_ok(remappr_part_start());
	remappr_screen_set_fallback(fallback);
	return NULL;
}

static void after(void *f)
{
	ARG_UNUSED(f);
	remappr_config_consumers_apply(NULL, 0);
}

ZTEST(screen, test_page_and_fallback)
{
	uint8_t page[1][4] = {{part_of_panel_a(), 0, 2, REMAPPR_SCREEN_PAGE_DEFAULT}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_RECT, .x = 10, .y = 10, .w = 4, .h = 4},
		{.kind = REMAPPR_SCREEN_RECT, .flags = REMAPPR_SCREEN_W_FRAME, .x = 20, .y = 20,
		 .w = 6, .h = 6},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 2};
	zassert_ok(check(&d));
	apply(&d);
	zassert_true(remappr_screen_has_page(0));
	zassert_false(remappr_screen_has_page(1));
	zassert_true(pixel(0, 11, 11), "filled rect");
	zassert_true(pixel(0, 20, 22), "frame edge");
	zassert_false(pixel(0, 22, 22), "frame inside");
	zassert_false(pixel(0, 0, 0), "a page, not the fallback");
	zassert_true(pixel(1, 0, 0), "display 1 has no page: fallback");

	remappr_config_consumers_apply(NULL, 0);
	zassert_false(remappr_screen_has_page(0));
	zassert_true(pixel(0, 0, 0), "no table: fallback again");
}

ZTEST(screen, test_strings_and_bitmaps_share_the_device_budget)
{
	static const char strings[8] = {0}; /* dark bytes before the bitmap */
	static const uint8_t bitmap[1] = {0xFF};
	static uint8_t big[256];
	uint8_t page[1][4] = {{part_of_panel_a(), 0, 1, 0}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_IMAGE, .x = 40, .y = 40, .w = 8, .h = 1, .arg = 0,
		 .arg2 = 8U | (1U << 8)},
	};
	struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
			     .widget_count = 1, .strings = strings, .strings_len = sizeof(strings),
			     .bitmaps = bitmap, .bitmaps_len = sizeof(bitmap)};

	zassert_ok(check(&d));
	apply(&d);
	zassert_true(pixel(0, 40, 40), "the bitmap, after the strings");
	zassert_true(pixel(0, 47, 40));

	/* Over CONFIG_REMAPPR_SCREEN_DATA_MAX together: refused. */
	memset(big, 0xFF, sizeof(big));
	d.bitmaps = big;
	d.bitmaps_len = sizeof(big) - sizeof(strings) + 1U;
	zassert_equal(check(&d), REMAPPR_CONFIG_ERR_BUDGET);
	d.bitmaps_len = sizeof(big) - sizeof(strings);
	zassert_ok(check(&d), "exactly the budget fits");
}

ZTEST(screen, test_values_and_bars)
{
	uint8_t page[1][4] = {{part_of_panel_a(), 0, 2, 0}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_VALUE, .x = 0, .y = 0, .w = 60, .h = 8,
		 .source = REMAPPR_SCREEN_SRC_BATTERY},
		{.kind = REMAPPR_SCREEN_BAR, .x = 0, .y = 40, .w = 102, .h = 6,
		 .source = REMAPPR_SCREEN_SRC_BATTERY, .arg2 = 100},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 2};

	battery = 42;
	apply(&d);
	/* "4": .#.#. top row starts at column 3 of the 5x7 cell. */
	zassert_true(pixel(0, 3, 0), "value drawn as text");
	zassert_true(pixel(0, 1 + 41, 42), "bar filled to 42 %");
	zassert_false(pixel(0, 1 + 43, 42), "bar empty past 42 %");

	battery = 80;
	remappr_screen_changed();
	zassert_true(pixel(0, 1 + 79, 42), "a change redraws");
}

ZTEST(screen, test_notified_values_are_not_polled)
{
	uint8_t page[1][4] = {{part_of_panel_a(), 0, 1, 0}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_BAR, .x = 0, .y = 40, .w = 102, .h = 6,
		 .source = REMAPPR_SCREEN_SRC_BATTERY, .arg2 = 100},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 1};

	battery = 42;
	apply(&d);
	zassert_true(pixel(0, 1 + 41, 42));

	/* The battery source says when it changes, so nothing redraws without
	 * that: no periodic wakeup for a page of notified values. */
	battery = 80;
	k_msleep(2 * CONFIG_REMAPPR_SCREEN_TICK_MS + 100);
	zassert_false(pixel(0, 1 + 79, 42), "no periodic redraw");

	remappr_screen_changed();
	zassert_true(pixel(0, 1 + 79, 42), "the notice redraws");
}

ZTEST(screen, test_check_refuses)
{
	uint8_t page[1][4] = {{9, 0, 1, 0}};
	struct tw w[] = {{.kind = REMAPPR_SCREEN_RECT, .x = 0, .y = 0, .w = 4, .h = 4}};
	struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
			     .widget_count = 1};

	zassert_equal(check(&d),
		      REMAPPR_CONFIG_ERR_REFERENCE, "no such part");

	page[0][0] = part_of_panel_a();
	w[0].x = 126; /* 126 + 4 > 128 */
	zassert_equal(check(&d), REMAPPR_CONFIG_ERR_BOUNDS,
		      "outside the panel");

	w[0].x = 0;
	w[0].y = 100; /* past 64 high, inside 128 turned: allowed */
	zassert_ok(check(&d));
}

/* Set on @p ref every pixel a 1-bit bitmap (rows of whole bytes, bit 7 =
 * leftmost) lights at (@p x, @p y) — worked out here, not by the canvas. */
static void expect_bitmap(struct remappr_canvas *ref, int x, int y, int w, int h,
			  const uint8_t *rows)
{
	const int stride = (w + 7) / 8;

	for (int r = 0; r < h; r++) {
		for (int c = 0; c < w; c++) {
			if ((rows[r * stride + c / 8] >> (7 - c % 8)) & 1U) {
				remappr_canvas_set(ref, x + c, y + r, true);
			}
		}
	}
}

ZTEST(screen, test_images)
{
	/* Pool: an 8x2 image at 0, a 10x3 one (2-byte rows) at 2, an 8x2 at 8. */
	static const uint8_t pool[] = {
		0xA5, 0x3C,                         /* 8x2   */
		0xFF, 0xC0, 0x80, 0x40, 0xAA, 0x80, /* 10x3  */
		0x0F, 0xF0,                         /* 8x2   */
	};
	uint8_t page[1][4] = {{part_of_panel_a(), 0, 4, 0}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_IMAGE, .x = 64, .y = 0, .w = 8, .h = 2, .arg = 0,
		 .arg2 = 8 | (2 << 8)},
		{.kind = REMAPPR_SCREEN_IMAGE, .x = 80, .y = 20, .w = 10, .h = 3, .arg = 2,
		 .arg2 = 10 | (3 << 8)},
		/* A filled box, then an image over it: clear bits leave it lit. */
		{.kind = REMAPPR_SCREEN_RECT, .x = 100, .y = 40, .w = 8, .h = 2},
		{.kind = REMAPPR_SCREEN_IMAGE, .x = 100, .y = 40, .w = 8, .h = 2, .arg = 8,
		 .arg2 = 8 | (2 << 8)},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 4, .bitmaps = pool, .bitmaps_len = sizeof(pool)};
	static uint8_t ref_buf[REMAPPR_CANVAS_BYTES(RC_W, RC_H)];
	struct remappr_canvas ref;

	zassert_ok(check(&d));
	apply(&d);

	remappr_canvas_init(&ref, ref_buf, RC_W, RC_H);
	expect_bitmap(&ref, 64, 0, 8, 2, &pool[0]);
	expect_bitmap(&ref, 80, 20, 10, 3, &pool[2]);
	remappr_canvas_fill(&ref, 100, 40, 8, 2, true);

	/* One pixel of margin round each image: nothing drawn outside it. */
	rc_box_matches(0, 63, 0, 10, 3, &ref, "8x2 image");
	rc_box_matches(0, 79, 19, 12, 5, &ref, "10x3 image, second in the pool");
	rc_box_matches(0, 99, 39, 10, 4, &ref, "image over a filled box");
}

ZTEST_SUITE(screen, NULL, setup, NULL, after, NULL);
