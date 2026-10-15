/*
 * Joystick analog-input unit tests (docs/input-layout-joystick-plan.md §4):
 * calibration with an off-centre rest, deadzones, the four response curves,
 * invert and config range checks. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip ztest cases over the pure joystick lib, no abstraction

#include <remappr/joystick.h>
#include <zephyr/ztest.h>

#define FULL REMAPPR_JOY_VALUE_MAX

static const struct remappr_joy_cal cal = {.min = 100, .centre = 2000, .max = 4000};

static struct remappr_joy_axis_cfg linear(void)
{
	struct remappr_joy_axis_cfg c;

	remappr_joy_axis_defaults(&c, 0);
	return c;
}

ZTEST(joystick_axis, test_defaults)
{
	struct remappr_joy_axis_cfg c;

	remappr_joy_axis_defaults(&c, 3);
	zassert_equal(c.out_axis, 3);
	zassert_equal(c.curve, REMAPPR_JOY_CURVE_LINEAR);
	zassert_equal(c.inner_pct, 0);
	zassert_true(remappr_joy_axis_cfg_ok(&c));
	remappr_joy_axis_defaults(&c, 6);
	zassert_equal(c.out_axis, REMAPPR_JOY_AXIS_OFF, "past the last axis");
}

ZTEST(joystick_axis, test_normalize_off_centre_rest)
{
	/* Each side scales on its own span, so the rest reads 0. */
	zassert_equal(remappr_joy_normalize(2000, &cal), 0);
	zassert_equal(remappr_joy_normalize(4000, &cal), FULL);
	zassert_equal(remappr_joy_normalize(100, &cal), -FULL);
	zassert_equal(remappr_joy_normalize(3000, &cal), FULL / 2);
	zassert_equal(remappr_joy_normalize(1050, &cal), -FULL / 2);
	zassert_equal(remappr_joy_normalize(4095, &cal), FULL, "clamped past max");
	zassert_equal(remappr_joy_normalize(0, &cal), -FULL, "clamped past min");
}

ZTEST(joystick_axis, test_normalize_degenerate_cal_reads_zero)
{
	struct remappr_joy_cal flat = {.min = 2000, .centre = 2000, .max = 2000};

	zassert_false(remappr_joy_cal_ok(&flat));
	zassert_equal(remappr_joy_normalize(3000, &flat), 0);
	zassert_true(remappr_joy_cal_ok(&cal));
}

ZTEST(joystick_axis, test_inner_deadzone)
{
	struct remappr_joy_axis_cfg c = linear();

	c.inner_pct = 10;
	zassert_equal(remappr_joy_shape(FULL / 10, &c), 0, "inside");
	zassert_equal(remappr_joy_shape(-FULL / 20, &c), 0, "inside, negative");
	zassert_equal(remappr_joy_shape(FULL, &c), FULL, "full stays full");
	/* Halfway between the edge of the deadzone and full. */
	zassert_within(remappr_joy_shape(FULL * 55 / 100, &c), FULL / 2, 2);
	zassert_within(remappr_joy_shape(-FULL * 55 / 100, &c), -FULL / 2, 2);
}

ZTEST(joystick_axis, test_outer_band_reads_full)
{
	struct remappr_joy_axis_cfg c = linear();

	c.outer_pct = 20;
	zassert_equal(remappr_joy_shape(FULL * 85 / 100, &c), FULL);
	zassert_equal(remappr_joy_shape(-FULL * 81 / 100, &c), -FULL);
	zassert_within(remappr_joy_shape(FULL * 40 / 100, &c), FULL / 2, 2);
}

ZTEST(joystick_axis, test_curves)
{
	struct remappr_joy_axis_cfg c = linear();
	int16_t half = FULL / 2;

	zassert_equal(remappr_joy_shape(half, &c), half);
	c.curve = REMAPPR_JOY_CURVE_RELAXED;
	zassert_within(remappr_joy_shape(half, &c), FULL / 4, 2);
	c.curve = REMAPPR_JOY_CURVE_PRECISE;
	zassert_within(remappr_joy_shape(half, &c), FULL / 8, 2);
	c.curve = REMAPPR_JOY_CURVE_AGGRESSIVE;
	zassert_within(remappr_joy_shape(half, &c), FULL * 3 / 4, 2);
	zassert_within(remappr_joy_shape(-half, &c), -FULL * 3 / 4, 2, "odd");
	/* Every curve keeps both ends. */
	for (uint8_t k = 0; k <= REMAPPR_JOY_CURVE_LAST; k++) {
		c.curve = k;
		zassert_equal(remappr_joy_shape(0, &c), 0);
		zassert_equal(remappr_joy_shape(FULL, &c), FULL);
		zassert_equal(remappr_joy_shape(-FULL, &c), -FULL);
	}
}

ZTEST(joystick_axis, test_invert)
{
	struct remappr_joy_axis_cfg c = linear();

	c.flags = REMAPPR_JOY_AXIS_FLAG_INVERT;
	zassert_equal(remappr_joy_axis_value(4000, &cal, &c), -FULL);
	zassert_equal(remappr_joy_axis_value(100, &cal, &c), FULL);
	zassert_equal(remappr_joy_axis_value(2000, &cal, &c), 0);
}

ZTEST(joystick_axis, test_cfg_range)
{
	struct remappr_joy_axis_cfg c = linear();

	c.out_axis = REMAPPR_JOY_AXIS_OFF;
	zassert_true(remappr_joy_axis_cfg_ok(&c));
	c.out_axis = 6;
	zassert_false(remappr_joy_axis_cfg_ok(&c), "no seventh axis");
	c.out_axis = 5;
	c.curve = REMAPPR_JOY_CURVE_LAST + 1;
	zassert_false(remappr_joy_axis_cfg_ok(&c), "unknown curve");
	c.curve = 0;
	c.inner_pct = 60;
	c.outer_pct = 40;
	zassert_false(remappr_joy_axis_cfg_ok(&c), "deadzones cover everything");
	c.outer_pct = 39;
	zassert_true(remappr_joy_axis_cfg_ok(&c));
	c.flags = 0xFE; /* unknown flag bits are a newer firmware's */
	zassert_true(remappr_joy_axis_cfg_ok(&c));
}

ZTEST_SUITE(joystick_axis, NULL, NULL, NULL, NULL, NULL);
