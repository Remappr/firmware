/*
 * Joystick calibration capture unit tests (docs/input-layout-joystick-plan.md
 * §4, CALIBRATE): begin, sweep, centre, finish; the not-ready and too-narrow
 * refusals keep the capture running. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip ztest cases over the pure joystick lib, no abstraction

#include <remappr/joystick.h>
#include <zephyr/ztest.h>

ZTEST(joystick_calib, test_sweep_centre_finish)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal out = {0};

	remappr_joy_calib_begin(&c, 2048);
	remappr_joy_calib_sample(&c, 3900);
	remappr_joy_calib_sample(&c, 150);
	remappr_joy_calib_sample(&c, 2500);
	zassert_true(remappr_joy_calib_centre(&c, 2010));
	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_OK);
	zassert_equal(out.min, 150);
	zassert_equal(out.centre, 2010);
	zassert_equal(out.max, 3900);
	zassert_false(c.active, "finish ends the capture");
	remappr_joy_calib_sample(&c, 4095);
	zassert_equal(c.max, 3900, "no capture, no sample");
}

ZTEST(joystick_calib, test_finish_needs_a_centre)
{
	struct remappr_joy_calib c = {0};
	struct remappr_joy_cal out = {0};

	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_NOT_READY);
	zassert_false(remappr_joy_calib_centre(&c, 2000), "not begun");
	remappr_joy_calib_begin(&c, 2000);
	remappr_joy_calib_sample(&c, 0);
	remappr_joy_calib_sample(&c, 4095);
	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_NOT_READY);
	zassert_true(c.active, "still capturing");
}

ZTEST(joystick_calib, test_too_narrow_keeps_capturing)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal out = {0};

	remappr_joy_calib_begin(&c, 2000);
	remappr_joy_calib_sample(&c, 2030); /* barely moved */
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &out),
		      REMAPPR_JOY_CALIB_TOO_NARROW);
	zassert_true(c.active);
	/* Sweep further and it finishes. */
	remappr_joy_calib_sample(&c, 1000);
	remappr_joy_calib_sample(&c, 3000);
	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_OK);
	zassert_true(remappr_joy_cal_ok(&out));
}

ZTEST(joystick_calib, test_cancel_drops)
{
	struct remappr_joy_calib c;

	remappr_joy_calib_begin(&c, 100);
	remappr_joy_calib_cancel(&c);
	zassert_false(c.active);
	zassert_false(c.centred);
}

ZTEST_SUITE(joystick_calib, NULL, NULL, NULL, NULL, NULL);
