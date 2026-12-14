/*
 * Joystick analog-input unit tests (docs/plans/input-layout-joystick-plan.md §4):
 * calibration with an off-centre rest, deadzones, the four response curves,
 * invert and config range checks. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

/* ---- a radial stick -------------------------------------------------------- */

static void stick(const int16_t n[2], const struct remappr_joy_axis_cfg *c,
		  int16_t out[2])
{
	const struct remappr_joy_axis_cfg *cfg[2] = {c, c};

	remappr_joy_shape_stick(n, cfg, out);
}

ZTEST(joystick_axis, test_radial_deadzone_is_round)
{
	struct remappr_joy_axis_cfg c = linear();
	const int16_t diagonal[2] = {3000, 3000};
	int16_t out[2];

	c.inner_pct = 10; /* 3276 */
	stick(diagonal, &c, out);
	/* 4242 from centre: out of the deadzone, though each axis is inside. */
	zassert_equal(remappr_joy_shape(3000, &c), 0, "per axis: dead");
	zassert_equal(out[0], 758, "got %d", out[0]);
	zassert_equal(out[1], 758);
}

ZTEST(joystick_axis, test_radial_on_an_axis_matches_per_axis)
{
	struct remappr_joy_axis_cfg c = linear();
	const int16_t right[2] = {16000, 0};
	int16_t out[2];

	c.inner_pct = 10;
	c.curve = REMAPPR_JOY_CURVE_AGGRESSIVE;
	stick(right, &c, out);
	zassert_equal(out[0], remappr_joy_shape(16000, &c));
	zassert_equal(out[1], 0);
}

ZTEST(joystick_axis, test_radial_corner_reads_a_full_circle)
{
	struct remappr_joy_axis_cfg c = linear();
	const int16_t corner[2] = {FULL, FULL};
	int16_t out[2];

	stick(corner, &c, out);
	zassert_equal(out[0], 23170, "full / sqrt 2, got %d", out[0]);
	zassert_equal(out[1], 23170);
}

ZTEST(joystick_axis, test_radial_inverts_per_axis)
{
	struct remappr_joy_axis_cfg x = linear();
	struct remappr_joy_axis_cfg y = linear();
	const struct remappr_joy_axis_cfg *cfg[2] = {&x, &y};
	const int16_t down[2] = {0, 20000};
	int16_t out[2];

	y.flags = REMAPPR_JOY_AXIS_FLAG_INVERT | REMAPPR_JOY_AXIS_FLAG_RADIAL;
	remappr_joy_shape_stick(down, cfg, out);
	zassert_equal(out[0], 0);
	zassert_equal(out[1], -20000);
}

ZTEST(joystick_axis, test_radial_centre_is_zero)
{
	struct remappr_joy_axis_cfg c = linear();
	const int16_t centre[2] = {0, 0};
	int16_t out[2] = {1, 1};

	stick(centre, &c, out);
	zassert_equal(out[0], 0);
	zassert_equal(out[1], 0);
}

/* ---- the noise filter ------------------------------------------------------ */

ZTEST(joystick_axis, test_defuzz)
{
	zassert_equal(remappr_joy_defuzz(2000, 2009, 20), 2000, "inside fuzz / 2");
	zassert_equal(remappr_joy_defuzz(2000, 2010, 20), 2002, "a quarter");
	zassert_equal(remappr_joy_defuzz(2000, 2030, 20), 2015, "half");
	zassert_equal(remappr_joy_defuzz(2000, 2040, 20), 2040, "a real move");
	zassert_equal(remappr_joy_defuzz(2000, 1960, 20), 1960);
	zassert_equal(remappr_joy_defuzz(2000, 2001, 0), 2001, "no filter");
}

ZTEST_SUITE(joystick_axis, NULL, NULL, NULL, NULL, NULL);
