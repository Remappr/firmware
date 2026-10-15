/*
 * Joystick calibration capture unit tests (docs/input-layout-joystick-plan.md
 * §4, CALIBRATE): begin, sweep, centre, finish; the not-ready and too-narrow
 * refusals keep the capture running; the timed holds it sees suggest the
 * inner and outer deadzones. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip ztest cases over the pure joystick lib, no abstraction

#include <remappr/joystick.h>
#include <zephyr/ztest.h>

/* A fake clock, ms: every sample below is 5 ms after the last (the poll). */
static uint32_t t;

static void at(struct remappr_joy_calib *c, int16_t raw)
{
	t += 5U;
	remappr_joy_calib_sample(c, raw, t);
}

static void begin(struct remappr_joy_calib *c, int16_t raw)
{
	t = 1000U;
	remappr_joy_calib_begin(c, raw, t);
}

ZTEST(joystick_calib, test_sweep_centre_finish)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal out = {0};

	begin(&c, 2048);
	at(&c, 3900);
	at(&c, 150);
	at(&c, 2500);
	zassert_true(remappr_joy_calib_centre(&c, 2010));
	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_OK);
	zassert_equal(out.min, 150);
	zassert_equal(out.centre, 2010);
	zassert_equal(out.max, 3900);
	zassert_false(c.active, "finish ends the capture");
	at(&c, 4095);
	zassert_equal(c.max, 3900, "no capture, no sample");
}

ZTEST(joystick_calib, test_finish_needs_a_centre)
{
	struct remappr_joy_calib c = {0};
	struct remappr_joy_cal out = {0};

	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_NOT_READY);
	zassert_false(remappr_joy_calib_centre(&c, 2000), "not begun");
	begin(&c, 2000);
	at(&c, 0);
	at(&c, 4095);
	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_NOT_READY);
	zassert_true(c.active, "still capturing");
}

ZTEST(joystick_calib, test_too_narrow_keeps_capturing)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal out = {0};

	begin(&c, 2000);
	at(&c, 2030); /* barely moved */
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &out),
		      REMAPPR_JOY_CALIB_TOO_NARROW);
	zassert_true(c.active);
	/* Sweep further and it finishes. */
	at(&c, 1000);
	at(&c, 3000);
	zassert_equal(remappr_joy_calib_finish(&c, &out), REMAPPR_JOY_CALIB_OK);
	zassert_true(remappr_joy_cal_ok(&out));
}

ZTEST(joystick_calib, test_cancel_drops)
{
	struct remappr_joy_calib c;

	begin(&c, 100);
	remappr_joy_calib_cancel(&c);
	zassert_false(c.active);
	zassert_false(c.centred);
}

/* Hold the stick at @p raw for 200 ms, with a little noise in the band. */
static void hold(struct remappr_joy_calib *c, int16_t raw)
{
	for (unsigned int i = 0; i < 40U; i++) {
		at(c, (int16_t)(raw + ((i & 1U) ? 9 : -9)));
	}
}

/* A calibration over 0..2000..4000: 20 counts are 1 % of either side. */
static void sweep(struct remappr_joy_calib *c)
{
	begin(c, 2000);
	at(c, 0);
	at(c, 4000);
}

ZTEST(joystick_calib, test_a_hold_is_timed_and_counts_once)
{
	struct remappr_joy_calib c;

	sweep(&c);
	for (unsigned int i = 0; i < 30U; i++) {
		at(&c, 2050); /* the last one 145 ms after the window opened */
	}
	zassert_equal(c.holds, 0, "5 ms short of a hold");
	at(&c, 2050);
	zassert_equal(c.holds, 1);
	hold(&c, 2050); /* still the same hold */
	zassert_equal(c.holds, 1);
	at(&c, 3000); /* moves away */
	hold(&c, 2040);
	zassert_equal(c.holds, 2, "a new hold after a move");
}

ZTEST(joystick_calib, test_a_still_stick_holds_without_samples)
{
	struct remappr_joy_calib c;

	sweep(&c);
	at(&c, 2030);
	/* A driver that reports only changes sends nothing while it is still. */
	remappr_joy_calib_tick(&c, t + 100U);
	zassert_equal(c.holds, 0);
	remappr_joy_calib_tick(&c, t + 160U);
	zassert_equal(c.holds, 1, "the tick sees it");
	zassert_equal(c.hold[0], 2030);
}

ZTEST(joystick_calib, test_a_slow_pass_is_not_a_hold)
{
	struct remappr_joy_calib c;

	sweep(&c);
	/* 2 counts every 5 ms: out of the 40-count band in about 105 ms. */
	for (int16_t raw = 2000; raw < 2800; raw += 2) {
		at(&c, raw);
	}
	zassert_equal(c.holds, 0, "moving, never still for 150 ms");
}

ZTEST(joystick_calib, test_suggests_inner_from_rest_holds)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;
	struct remappr_joy_suggest s;

	sweep(&c);
	hold(&c, 2000);
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	/* Flicked and let go twice: it lands 3 % high, then 2 % low. */
	at(&c, 3900);
	hold(&c, 2060);
	at(&c, 100);
	hold(&c, 1960);
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	remappr_joy_calib_suggest(&c, &cal, &s);
	zassert_equal(s.inner_pct, 4, "worst rest 3 %% + 1, got %u", s.inner_pct);
	zassert_equal(s.outer_pct, REMAPPR_JOY_SUGGEST_NONE, "no end held");
}

ZTEST(joystick_calib, test_suggests_outer_from_edge_holds)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;
	struct remappr_joy_suggest s;

	sweep(&c);
	hold(&c, 3960);	/* 98 % up */
	hold(&c, 100);	/* 95 % down: the weakest reach */
	hold(&c, 1400);	/* 30 %: neither rest nor end */
	hold(&c, 2000);
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	remappr_joy_calib_suggest(&c, &cal, &s);
	zassert_equal(s.outer_pct, 6, "100 - 95 + 1, got %u", s.outer_pct);
	zassert_equal(s.inner_pct, 1, "rested on the centre: margin only");
}

ZTEST(joystick_calib, test_no_holds_no_suggestion)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;
	struct remappr_joy_suggest s;

	sweep(&c);
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	remappr_joy_calib_suggest(&c, &cal, &s);
	zassert_equal(s.inner_pct, REMAPPR_JOY_SUGGEST_NONE);
	zassert_equal(s.outer_pct, REMAPPR_JOY_SUGGEST_NONE);
}

ZTEST(joystick_calib, test_bands_bound_the_suggestions)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;
	struct remappr_joy_suggest s;

	sweep(&c);
	hold(&c, 2240);	/* 12 % off centre: still a rest */
	hold(&c, 2420);	/* 21 %: what once suggested inner 21 %, now ignored */
	hold(&c, 3820);	/* 91 %: the weakest end */
	hold(&c, 3500);	/* 75 %: short of an end, ignored */
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	remappr_joy_calib_suggest(&c, &cal, &s);
	zassert_equal(s.inner_pct, 13, "12 + 1, got %u", s.inner_pct);
	zassert_equal(s.outer_pct, 10, "100 - 91 + 1, got %u", s.outer_pct);
}

ZTEST(joystick_calib, test_holds_keep_the_latest)
{
	struct remappr_joy_calib c;

	sweep(&c);
	for (unsigned int i = 0; i < REMAPPR_JOY_CALIB_HOLDS + 3U; i++) {
		at(&c, 3900); /* move between holds */
		hold(&c, (int16_t)(2000 + (i & 1U) * 100));
	}
	zassert_equal(c.holds, REMAPPR_JOY_CALIB_HOLDS, "the buffer stays full");
}

ZTEST_SUITE(joystick_calib, NULL, NULL, NULL, NULL, NULL);
