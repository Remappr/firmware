/*
 * Pointer motion transform (lib/mouse motion.c) on native_sim: identity
 * defaults, CPI scaling with carried remainders, the acceleration curve, axis
 * swap and inverts, the scroll divisor and the button map.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/mouse.h>

static struct remappr_mouse_motion m;
static struct remappr_mouse_xform x;

static void before(void *f)
{
	ARG_UNUSED(f);
	remappr_mouse_motion_defaults(&m);
	remappr_mouse_xform_reset(&x);
}

ZTEST_SUITE(mouse_motion, NULL, NULL, before, NULL, NULL);

static void move(int32_t dx, int32_t dy, int32_t ex, int32_t ey)
{
	int32_t out[2];

	remappr_mouse_xform_move(&x, &m, dx, dy, out);
	zassert_equal(out[0], ex, "x %d != %d", out[0], ex);
	zassert_equal(out[1], ey, "y %d != %d", out[1], ey);
}

ZTEST(mouse_motion, test_defaults_are_identity)
{
	int32_t w[2];

	move(5, -7, 5, -7);
	remappr_mouse_xform_wheel(&x, &m, -1, 2, w);
	zassert_equal(w[0], -1);
	zassert_equal(w[1], 2);
	for (uint8_t i = 0; i < REMAPPR_MOUSE_BUTTONS; i++) {
		zassert_equal(remappr_mouse_map_button(&m, i), i);
	}
	zassert_equal(remappr_mouse_map_button(&m, REMAPPR_MOUSE_BUTTONS), -1);
}

ZTEST(mouse_motion, test_native_only_is_identity)
{
	m.native_cpi = 800;
	move(9, -3, 9, -3);
}

ZTEST(mouse_motion, test_cpi_scales_down_and_carries)
{
	m.native_cpi = 800;
	m.cpi = 400; /* half */
	move(1, -1, 0, 0);
	move(1, -1, 1, -1); /* the halves add up, symmetric for negatives */
	move(3, 0, 1, 0);
	move(1, 0, 1, 0);
}

ZTEST(mouse_motion, test_cpi_scales_up)
{
	m.native_cpi = 800;
	m.cpi = 1600;
	move(3, -2, 6, -4);
}

ZTEST(mouse_motion, test_no_drift_over_many_samples)
{
	int32_t sum = 0;
	int32_t out[2];

	m.native_cpi = 1000;
	m.cpi = 333;
	for (int i = 0; i < 3000; i++) {
		remappr_mouse_xform_move(&x, &m, 1, 0, out);
		sum += out[0];
	}
	zassert_equal(sum, 999, "3000 counts at 0.333 -> %d", sum);
}

ZTEST(mouse_motion, test_accel_curve_by_sample_speed)
{
	static const struct remappr_mouse_accel_point curve[] = {
		{ .speed_in = 0, .mult_x100 = 100 },
		{ .speed_in = 10, .mult_x100 = 200 },
	};

	m.accel = curve;
	m.accel_point_count = 2;
	m.native_cpi = 800;
	move(4, 0, 4, 0);    /* slow: 1.0x */
	move(10, 5, 20, 10); /* max |d| = 10: 2.0x on both axes */
	zassert_equal(remappr_mouse_accel_mult(curve, 2, 9), 100);
	zassert_equal(remappr_mouse_accel_mult(NULL, 0, 99), 100);
}

ZTEST(mouse_motion, test_swap_then_invert)
{
	m.flags = REMAPPR_MOUSE_FLAG_SWAP_XY | REMAPPR_MOUSE_FLAG_INVERT_X;
	/* swap: (2, 7) -> (7, 2); invert X: -> (-7, 2) */
	move(2, 7, -7, 2);
	m.flags = REMAPPR_MOUSE_FLAG_INVERT_Y;
	move(2, 7, 2, -7);
}

ZTEST(mouse_motion, test_wheel_invert_and_divisor)
{
	int32_t w[2];

	m.flags = REMAPPR_MOUSE_FLAG_INVERT_WHEEL;
	m.scroll_divisor = 4;
	remappr_mouse_xform_wheel(&x, &m, 3, 0, w);
	zassert_equal(w[0], 0, "3 of 4 counts: no step yet");
	remappr_mouse_xform_wheel(&x, &m, 1, 0, w);
	zassert_equal(w[0], -1, "the 4th count completes an inverted step");
	remappr_mouse_xform_wheel(&x, &m, 0, -8, w);
	zassert_equal(w[1], -2);
}

ZTEST(mouse_motion, test_button_map)
{
	m.button_map[0] = 1; /* left reports as right */
	m.button_map[1] = 0;
	m.button_map[3] = REMAPPR_MOUSE_BUTTON_OFF;
	zassert_equal(remappr_mouse_map_button(&m, 0), 1);
	zassert_equal(remappr_mouse_map_button(&m, 1), 0);
	zassert_equal(remappr_mouse_map_button(&m, 3), -1);
	zassert_equal(remappr_mouse_map_button(&m, 2), 2);
}
