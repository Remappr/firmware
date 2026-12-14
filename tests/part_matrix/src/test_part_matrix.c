/*
 * The keyboard matrix as a part (drivers/input/kbd_matrix/remappr_kbd_matrix_adapter.c):
 * two remappr,kbd-matrix nodes register two MATRIX parts, each settles with its
 * devicetree scan timing as its defaults, and the personality's set / reset
 * reach the right driver instance.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the matrix part adapter, no abstraction

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <remappr/kbd_matrix.h>
#include <remappr/part_registry.h>

static const struct device *const mat_a = DEVICE_DT_GET(DT_NODELABEL(matrix_a));
static const struct device *const mat_b = DEVICE_DT_GET(DT_NODELABEL(matrix_b));

/* The part index of matrix @p dev. */
static int index_of(const struct device *dev)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (remappr_part_at(i)->dev == dev) {
			return i;
		}
	}
	return -ENOENT;
}

static struct remappr_kbd_matrix_timing timing(const struct device *dev)
{
	struct remappr_kbd_matrix_timing t = {0};

	zassert_ok(remappr_kbd_matrix_get_timing(dev, &t));
	return t;
}

static void *suite_setup(void)
{
	zassert_ok(remappr_part_start());
	return NULL;
}

ZTEST_SUITE(part_matrix, NULL, suite_setup, NULL, NULL, NULL);

ZTEST(part_matrix, test_1_every_matrix_is_a_part)
{
	int seen = 0;

	zassert_equal(remappr_part_count(), 2);
	zassert_true(index_of(mat_a) >= 0);
	zassert_true(index_of(mat_b) >= 0);
	for (int i = remappr_part_find(REMAPPR_SENSOR_CLASS_MATRIX,
				       REMAPPR_SENSOR_SCAN_PERIOD_MS);
	     i >= 0; i = remappr_part_find_next((uint8_t)(i + 1), REMAPPR_SENSOR_CLASS_MATRIX,
						 REMAPPR_SENSOR_SCAN_PERIOD_MS)) {
		seen++;
	}
	zassert_equal(seen, 2, "the personality walks both");
}

ZTEST(part_matrix, test_2_set_reaches_its_own_instance)
{
	const uint8_t a = (uint8_t)index_of(mat_a);
	int32_t applied = 0;

	zassert_ok(remappr_part_set(a, REMAPPR_SENSOR_SCAN_PERIOD_MS, 1, &applied));
	zassert_equal(applied, 1);
	zassert_ok(remappr_part_set(a, REMAPPR_SENSOR_DEBOUNCE_PRESS_MS, 4, &applied));
	zassert_equal(timing(mat_a).poll_period_ms, 1);
	zassert_equal(timing(mat_a).press_ms, 4);
	zassert_equal(timing(mat_a).release_ms, 12, "the other window kept");
	zassert_equal(timing(mat_b).poll_period_ms, 5, "the other matrix untouched");
}

ZTEST(part_matrix, test_3_reset_goes_back_to_the_devicetree)
{
	const uint8_t a = (uint8_t)index_of(mat_a);
	const uint8_t b = (uint8_t)index_of(mat_b);
	int32_t applied = 0;

	zassert_ok(remappr_part_reset(a, REMAPPR_SENSOR_SCAN_PERIOD_MS, &applied));
	zassert_equal(applied, 2);
	zassert_ok(remappr_part_reset(a, REMAPPR_SENSOR_DEBOUNCE_PRESS_MS, &applied));
	zassert_equal(timing(mat_a).press_ms, 8);

	zassert_ok(remappr_part_set(b, REMAPPR_SENSOR_DEBOUNCE_RELEASE_MS, 3, &applied));
	zassert_ok(remappr_part_reset(b, REMAPPR_SENSOR_DEBOUNCE_RELEASE_MS, &applied));
	zassert_equal(applied, 20, "its own devicetree value");
}

/* Eager press is the devicetree default; a board can choose defer, and the app
 * can switch either way at runtime through the "Eager press" setting. */
ZTEST(part_matrix, test_5_eager_press_setting)
{
	const int a = index_of(mat_a);
	const int b = index_of(mat_b);
	int32_t applied;

	zassert_true(timing(mat_a).eager_press, "eager by default");
	zassert_false(timing(mat_b).eager_press, "debounce-press-mode = defer");

	zassert_ok(remappr_part_set(a, REMAPPR_SENSOR_EAGER_PRESS, 0, &applied));
	zassert_false(timing(mat_a).eager_press);
	zassert_ok(remappr_part_reset(a, REMAPPR_SENSOR_EAGER_PRESS, &applied));
	zassert_true(timing(mat_a).eager_press, "reset: back to the devicetree mode");
	zassert_ok(remappr_part_set(b, REMAPPR_SENSOR_EAGER_PRESS, 1, &applied));
	zassert_true(timing(mat_b).eager_press);
}

ZTEST(part_matrix, test_4_range_and_unknown_ids)
{
	const uint8_t a = (uint8_t)index_of(mat_a);
	int32_t applied = 0;

	/* 0 is not the driver's "devicetree default" here: it snaps to the
	 * range's 1 ms; remappr_part_reset is the way back to the default. */
	zassert_ok(remappr_part_set(a, REMAPPR_SENSOR_SCAN_PERIOD_MS, 0, &applied));
	zassert_equal(applied, 1);
	zassert_ok(remappr_part_reset(a, REMAPPR_SENSOR_SCAN_PERIOD_MS, &applied));
	zassert_equal(remappr_part_set(a, REMAPPR_SENSOR_RESOLUTION, 800, &applied), -ENOENT);
}
