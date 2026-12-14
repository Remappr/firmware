/*
 * HOST namespace (display part design §4) through the control core: the keys
 * the stored page shows, values pushed by the host and read by the screens,
 * and the clock drawn from the host time in every format.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/config_consumer.h>
#include <remappr/config_store.h>
#include <remappr/control.h>
#include <remappr/display_part.h>
#include <remappr/host_values.h>
#include <remappr/host_values_svc.h>
#include <remappr/part_registry.h>
#include <remappr/power_svc.h>
#include <remappr/screen_svc.h>

#include "display_builder.h"
#include "render_check.h"

#define PANEL_A DEVICE_DT_GET(DT_NODELABEL(panel_a))
#define SLOT_SZ 1024U

static struct remappr_control ctrl;
static struct remappr_config_store store;
static uint8_t ram[2][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct bb hb;

static int r_read(void *c, uint8_t s, uint32_t o, void *d, size_t n)
{ ARG_UNUSED(c); memcpy(d, &ram[s][o], n); return 0; }
static int r_erase(void *c, uint8_t s)
{ ARG_UNUSED(c); memset(ram[s], 0xFF, SLOT_SZ); return 0; }
static int r_write(void *c, uint8_t s, uint32_t o, const void *d, size_t n)
{ ARG_UNUSED(c); memcpy(&ram[s][o], d, n); return 0; }

static const struct remappr_flash_backend be = {
	.slot_size = SLOT_SZ, .read = r_read, .erase = r_erase, .write = r_write,
};

#define URESP_INNER (1U + 8U)
#define URESP_DATA  (URESP_INNER + REMAPPR_CONTROL_RESP_HDR_LEN)

/* One HOST verb; @return its status, the reply data in @p resp from URESP_DATA. */
static uint8_t host(uint8_t cmd, const uint8_t *arg, uint16_t arg_len, uint8_t *resp)
{
	uint8_t buf[64] = {REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION, REMAPPR_NS_HOST,
			   0, 0x10, 0, 0, 0, 0, cmd, 0x42, (uint8_t)arg_len, 0};

	if (arg_len > 0U) { /* memcpy from NULL is undefined even for 0 bytes (UBSan) */
		memcpy(&buf[13], arg, arg_len);
	}
	zassert_true(remappr_control_dispatch_universal(&ctrl, buf, 13U + arg_len, resp, 64) > 0);
	return resp[URESP_INNER + 2];
}

static uint8_t set(uint8_t key, uint8_t type, uint8_t off, uint8_t total, const void *d,
		   uint8_t len)
{
	uint8_t arg[REMAPPR_HOST_SET_HDR_LEN + REMAPPR_HOST_DATA_MAX] = {key, type, off, total};
	uint8_t resp[64];

	memcpy(&arg[REMAPPR_HOST_SET_HDR_LEN], d, len);
	return host(REMAPPR_HOST_SET_VALUE, arg, REMAPPR_HOST_SET_HDR_LEN + len, resp);
}

static uint8_t part_a(void)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (remappr_part_at(i)->dev == PANEL_A) {
			return i;
		}
	}
	return 0xFF;
}

static void *setup(void)
{
	const struct remappr_device_info info = {.schema_version = 2, .hw_rev = 1};

	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	remappr_control_init(&ctrl, &info, &store, NULL, NULL);
	remappr_host_values_control_wire(&ctrl);
	return NULL;
}

static void after(void *f)
{
	ARG_UNUSED(f);
	remappr_config_consumers_apply(NULL, 0);
}

ZTEST(host, test_keys_the_page_shows)
{
	uint8_t page[1][4] = {{part_a(), 0, 3, 0}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_CLOCK, .x = 0, .y = 0, .w = 60, .h = 8},
		{.kind = REMAPPR_SCREEN_VALUE, .x = 0, .y = 10, .w = 60, .h = 8,
		 .source = REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_CPU},
		{.kind = REMAPPR_SCREEN_BAR, .x = 0, .y = 20, .w = 60, .h = 8, .arg2 = 100,
		 .source = REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_CPU},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 3};
	uint8_t resp[64];

	bb_init(&hb);
	bb_display(&hb, &d);
	bb_finalize(&hb, 1, 1, 1);
	remappr_config_consumers_apply(hb.buf, hb.len);

	zassert_equal(host(REMAPPR_HOST_GET_KEYS, NULL, 0, resp), REMAPPR_CTRL_OK);
	zassert_equal(resp[URESP_DATA], 1, "ver");
	zassert_equal(resp[URESP_DATA + 1], 2, "TIME and CPU, each once");
	zassert_equal(resp[URESP_DATA + 2], REMAPPR_HOST_KEY_TIME);
	zassert_equal(resp[URESP_DATA + 3], REMAPPR_HOST_KEY_CPU);
}

ZTEST(host, test_values_reach_the_screen)
{
	struct remappr_screen_value v;
	const uint8_t t[4] = {0xB8, 0xB0, 0x00, 0x00}; /* 45240 s = 12:34:00 */
	const uint8_t cpu[4] = {37, 0, 0, 0};
	uint8_t resp[64];

	zassert_equal(set(REMAPPR_HOST_KEY_TIME, REMAPPR_HOST_TIME, 0, 4, t, 4), REMAPPR_CTRL_OK);
	zassert_ok(remappr_screen_read(REMAPPR_SCREEN_SRC_HOST_TIME, &v));
	zassert_true(v.num >= 45240 && v.num < 45245);

	zassert_equal(set(REMAPPR_HOST_KEY_CPU, REMAPPR_HOST_INT, 0, 4, cpu, 4), REMAPPR_CTRL_OK);
	zassert_ok(remappr_screen_read(REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_CPU, &v));
	zassert_equal(v.num, 37);

	zassert_equal(set(REMAPPR_HOST_KEY_USER_FIRST, REMAPPR_HOST_TEXT, 0, 11, "Hello", 5),
		      REMAPPR_CTRL_OK);
	zassert_equal(set(REMAPPR_HOST_KEY_USER_FIRST, REMAPPR_HOST_TEXT, 5, 11, " world", 6),
		      REMAPPR_CTRL_OK);
	zassert_ok(remappr_screen_read(REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_USER_FIRST, &v));
	zassert_equal(v.text_len, 11);
	zassert_mem_equal(v.text, "Hello world", 11);

	zassert_equal(set(0, REMAPPR_HOST_INT, 0, 4, cpu, 4), REMAPPR_CTRL_ERR_ARG, "no key 0");

	zassert_equal(host(REMAPPR_HOST_CLEAR, NULL, 0, resp), REMAPPR_CTRL_OK);
	zassert_equal(remappr_screen_read(REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_CPU, &v),
		      -ENODATA);
}

/* Expect @p s in font @p scale at (@p x, @p y) on @p ref. */
static void expect_text(struct remappr_canvas *ref, int x, int y, const char *s, uint8_t scale)
{
	(void)remappr_canvas_text(ref, x, y, s, strlen(s), scale);
}

ZTEST(host, test_clock_renders)
{
	uint8_t page[1][4] = {{part_a(), 0, 4, 0}};
	const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_CLOCK, .x = 0, .y = 0, .w = 64, .h = 8,
		 .source = REMAPPR_SCREEN_CLOCK_HM},
		{.kind = REMAPPR_SCREEN_CLOCK, .x = 0, .y = 10, .w = 64, .h = 8,
		 .source = REMAPPR_SCREEN_CLOCK_HMS},
		{.kind = REMAPPR_SCREEN_CLOCK, .x = 0, .y = 20, .w = 64, .h = 8,
		 .source = REMAPPR_SCREEN_CLOCK_DATE},
		{.kind = REMAPPR_SCREEN_CLOCK, .x = 0, .y = 30, .w = 64, .h = 16,
		 .font = REMAPPR_SCREEN_FONT_LARGE, .source = REMAPPR_SCREEN_CLOCK_HM},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 4};
	/* 2026-11-13 12:34:56, local seconds since 1970. */
	const uint32_t t = 1794573296U;
	const uint8_t tb[4] = {(uint8_t)t, (uint8_t)(t >> 8), (uint8_t)(t >> 16),
			       (uint8_t)(t >> 24)};
	static uint8_t ref_buf[REMAPPR_CANVAS_BYTES(RC_W, RC_H)];
	struct remappr_canvas ref;
	uint8_t resp[64];

	bb_init(&hb);
	bb_display(&hb, &d);
	bb_finalize(&hb, 1, 1, 1);

	/* No time from the host yet: dashes in each format's shape. */
	zassert_equal(host(REMAPPR_HOST_CLEAR, NULL, 0, resp), REMAPPR_CTRL_OK);
	remappr_config_consumers_apply(hb.buf, hb.len);
	remappr_canvas_init(&ref, ref_buf, RC_W, RC_H);
	expect_text(&ref, 0, 0, "--:--", 1);
	expect_text(&ref, 0, 10, "--:--:--", 1);
	expect_text(&ref, 0, 20, "----------", 1);
	expect_text(&ref, 0, 30, "--:--", 2);
	rc_box_matches(0, 0, 0, 64, 46, &ref, "no time: dashes");

	/* The host's time, in every format. The seconds may tick over while the
	 * redraw runs, so HMS is held to its "hh:mm:" six cells. */
	zassert_equal(set(REMAPPR_HOST_KEY_TIME, REMAPPR_HOST_TIME, 0, 4, tb, 4),
		      REMAPPR_CTRL_OK);
	remappr_canvas_init(&ref, ref_buf, RC_W, RC_H);
	expect_text(&ref, 0, 0, "12:34", 1);
	expect_text(&ref, 0, 10, "12:34:", 1);
	expect_text(&ref, 0, 20, "2026-11-13", 1);
	expect_text(&ref, 0, 30, "12:34", 2);
	rc_box_matches(0, 0, 0, 64, 8, &ref, "HM");
	rc_box_matches(0, 0, 10, 6 * REMAPPR_FONT_CELL_W, 8, &ref, "HMS hh:mm:");
	rc_box_matches(0, 0, 20, 64, 8, &ref, "DATE");
	rc_box_matches(0, 0, 30, 64, 16, &ref, "HM, large font");
}

/* ---- periodic redraw: only for what changes with no notice, never asleep ---- */

/* Pixel of the CPU bar 30 % along: lit while CPU = 37, dark once it expired. */
#define BAR_X (1 + 30)
#define BAR_Y 22
/* Long enough for a value to expire and the next periodic redraw to show it. */
#define EXPIRE_MS (CONFIG_REMAPPR_HOST_VALUES_TTL_MS + 2 * CONFIG_REMAPPR_SCREEN_TICK_MS)

static bool bar_lit(void)
{
	k_msleep(20);
	struct remappr_canvas *cv = remappr_display_begin(0);
	const bool on = remappr_canvas_get(cv, BAR_X, BAR_Y);

	(void)remappr_display_end(0);
	return on;
}

/* A page with one bar of the host's CPU value, and CPU = 37 pushed. */
static void cpu_bar_page(void)
{
	static uint8_t page[1][4];
	static const struct tw w[] = {
		{.kind = REMAPPR_SCREEN_BAR, .x = 0, .y = 20, .w = 102, .h = 6, .arg2 = 100,
		 .source = REMAPPR_SCREEN_SRC_HOST + REMAPPR_HOST_KEY_CPU},
	};
	const struct tdisplay d = {.ver = 1, .pages = page, .page_count = 1, .widgets = w,
				   .widget_count = 1};
	const uint8_t cpu[4] = {37, 0, 0, 0};

	zassert_ok(remappr_part_start());
	page[0][0] = part_a();
	page[0][2] = 1;
	bb_init(&hb);
	bb_display(&hb, &d);
	bb_finalize(&hb, 1, 1, 1);
	remappr_config_consumers_apply(hb.buf, hb.len);
	zassert_equal(set(REMAPPR_HOST_KEY_CPU, REMAPPR_HOST_INT, 0, 4, cpu, 4), REMAPPR_CTRL_OK);
	zassert_true(bar_lit(), "a pushed value draws at once");
}

ZTEST(host, test_expired_value_redraws_on_its_own)
{
	cpu_bar_page();
	k_msleep(EXPIRE_MS);
	zassert_false(bar_lit(), "the periodic redraw shows the value gone");
}

ZTEST(host, test_no_periodic_redraw_asleep)
{
	const struct remappr_power_settings quick = {
		.set = REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP,
		.t = {.idle_ms = 50, .sleep_ms = 100},
	};

	remappr_power_svc_apply(&quick);
	zassert_ok(remappr_power_svc_start());
	k_msleep(300);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP);

	cpu_bar_page();
	k_msleep(EXPIRE_MS);
	zassert_true(bar_lit(), "asleep: no periodic redraw, the old frame stays");

	remappr_power_svc_activity();
	k_msleep(50);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE);
	zassert_false(bar_lit(), "waking redraws at once");

	remappr_power_svc_apply(NULL);
}

ZTEST_SUITE(host, NULL, setup, NULL, after, NULL);
