/*
 * Display parts (display part design §2): one DISPLAY part per panel, each
 * with its size (GET_IO), brightness / invert / rotation and its own canvas.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <remappr/display_part.h>
#include <remappr/part_registry.h>

#define PANEL_A DEVICE_DT_GET(DT_NODELABEL(panel_a))
#define PANEL_B DEVICE_DT_GET(DT_NODELABEL(panel_b))

static const struct remappr_part *part_of(const struct device *dev)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (remappr_part_at(i)->dev == dev) {
			return remappr_part_at(i);
		}
	}
	return NULL;
}

static int redraws;
static uint8_t redrawn;

static void on_redraw(uint8_t d)
{
	redraws++;
	redrawn = d;
}

static void *setup(void)
{
	zassert_ok(remappr_part_start());
	remappr_display_set_redraw(on_redraw);
	return NULL;
}

ZTEST(display_part, test_one_part_per_panel)
{
	zassert_equal(remappr_display_count(), 2);
	zassert_equal(remappr_part_class_count(REMAPPR_SENSOR_CLASS_DISPLAY), 2);
	zassert_equal(remappr_display_of(PANEL_B), 1);
	zassert_equal_ptr(remappr_display_dev(0), PANEL_A);

	const struct remappr_part *b = part_of(PANEL_B);

	zassert_not_null(b);
	zassert_str_equal(b->desc->name, "Display");
	zassert_equal(b->desc->io_count, 1U);
	zassert_equal(b->desc->io[0].kind, REMAPPR_PART_IO_DISPLAY);
	zassert_equal(b->desc->io[0].a, 128, "width");
	zassert_equal(b->desc->io[0].b, 32, "height");
	zassert_not_null(remappr_part_setting_find(b->desc, REMAPPR_SENSOR_BRIGHTNESS));
	zassert_not_null(remappr_part_setting_find(b->desc, REMAPPR_SENSOR_INVERT));
	zassert_not_null(remappr_part_setting_find(b->desc, REMAPPR_SENSOR_ROTATION));
	zassert_not_null(remappr_part_setting_find(b->desc, REMAPPR_SENSOR_SLEEP_MODE));
}

ZTEST(display_part, test_board_defaults)
{
	const struct remappr_part *b = part_of(PANEL_B);
	int32_t v;

	zassert_ok(b->api->get(b->dev, 0U, REMAPPR_SENSOR_ROTATION, &v));
	zassert_equal(v, REMAPPR_SENSOR_ROTATION_90);
	zassert_ok(b->api->get(b->dev, 0U, REMAPPR_SENSOR_BRIGHTNESS, &v));
	zassert_equal(v, 60);

	/* Turned 90 degrees, the 128x32 panel draws as 32x128. */
	struct remappr_canvas *cv = remappr_display_begin(1);

	zassert_not_null(cv);
	zassert_equal(cv->w, 32);
	zassert_equal(cv->h, 128);
	remappr_canvas_text(cv, 0, 0, "Hi", 2, 1);
	zassert_ok(remappr_display_end(1));
}

ZTEST(display_part, test_settings)
{
	const struct remappr_part *a = part_of(PANEL_A);
	int32_t v, applied;

	zassert_ok(a->api->get(a->dev, 0U, REMAPPR_SENSOR_BRIGHTNESS, &v));
	zassert_equal(v, 100, "full unless the board says otherwise");
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_BRIGHTNESS, 30, &applied));
	zassert_equal(applied, 30);
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_INVERT, 1, &applied));
	zassert_ok(a->api->get(a->dev, 0U, REMAPPR_SENSOR_INVERT, &v));
	zassert_equal(v, 1);
	zassert_equal(a->api->set(a->dev, 0U, REMAPPR_SENSOR_RESOLUTION, 1, &applied), -EINVAL);

	/* A rotation resets the canvas and asks the consumer to draw again. */
	redraws = 0;
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_ROTATION, REMAPPR_SENSOR_ROTATION_270,
			       &applied));
	zassert_equal(redraws, 1);
	zassert_equal(redrawn, 0);
	struct remappr_canvas *cv = remappr_display_begin(0);

	zassert_equal(cv->w, 64);
	zassert_equal(cv->h, 128);
	zassert_ok(remappr_display_end(0));
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_ROTATION, REMAPPR_SENSOR_ROTATION_0,
			       &applied));
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_INVERT, 0, &applied));
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_BRIGHTNESS, 100, &applied));
}

ZTEST(display_part, test_sleep_levels)
{
	const struct remappr_part *a = part_of(PANEL_A);
	int32_t applied;

	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_SLEEP_MODE, REMAPPR_SENSOR_SLEEP_DIM,
			       &applied));
	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));
	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
	zassert_ok(a->api->set(a->dev, 0U, REMAPPR_SENSOR_SLEEP_MODE, REMAPPR_SENSOR_SLEEP_OFF,
			       &applied));
	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));
	zassert_ok(remappr_part_power(REMAPPR_POWER_ACTIVE));
}

ZTEST(display_part, test_no_such_display)
{
	zassert_is_null(remappr_display_begin(2));
	zassert_equal(remappr_display_end(2), -ENOENT);
	zassert_equal(remappr_display_of(NULL), -ENOENT);
}

ZTEST_SUITE(display_part, NULL, setup, NULL, NULL, NULL);
