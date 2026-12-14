/*
 * Joystick calibration capture unit tests (docs/plans/input-layout-joystick-plan.md
 * §4, CALIBRATE): begin, sweep, centre, finish; the not-ready and too-narrow
 * refusals keep the capture running; the centre is the midpoint of the rests
 * and the noise filter their widest jitter; the timed holds suggest the inner
 * and outer deadzones, and a radial stick's rim its outer one. Pure,
 * native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
	zassert_equal(out.centre, 2010, "no rest seen: the CENTRE reading");
	zassert_equal(out.max, 3900);
	zassert_equal(out.fuzz, 0, "no rest seen, no noise filter");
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

/* Hold the stick at @p raw for 200 ms, jittering @p amp counts either way. */
static void hold_noisy(struct remappr_joy_calib *c, int16_t raw, int16_t amp)
{
	for (unsigned int i = 0; i < 40U; i++) {
		at(c, (int16_t)(raw + ((i & 1U) ? amp : -amp)));
	}
}

/* Hold the stick at @p raw for 200 ms, with a little noise in the band. */
static void hold(struct remappr_joy_calib *c, int16_t raw)
{
	hold_noisy(c, raw, 9);
}

/* A capture over 0..2000..4000 (20 counts are 1 % of either side), begun
 * at the current time. */
static void sweep_now(struct remappr_joy_calib *c)
{
	remappr_joy_calib_begin(c, 2000, t);
	at(c, 0);
	at(c, 4000);
}

static void sweep(struct remappr_joy_calib *c)
{
	t = 1000U;
	sweep_now(c);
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
	zassert_equal(c.hold[0], 2050);
	zassert_equal(c.spread[0], 18, "its jitter, end to end");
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
	zassert_equal(c.spread[0], 0);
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

ZTEST(joystick_calib, test_a_held_window_moves_its_hold)
{
	struct remappr_joy_calib c;

	sweep(&c);
	hold(&c, 2000);
	at(&c, 2030); /* creeps, still inside the band: 1991..2030 */
	zassert_equal(c.holds, 1);
	zassert_equal(c.hold[0], 2010);
	zassert_equal(c.spread[0], 39);
}

ZTEST(joystick_calib, test_centre_takes_the_window_it_rests_in)
{
	struct remappr_joy_calib c;

	sweep(&c);
	hold(&c, 2040);
	zassert_true(remappr_joy_calib_centre(&c, 2049));
	zassert_equal(c.centre, 2040, "the window's midpoint, not the last reading");
}

ZTEST(joystick_calib, test_centre_is_the_midpoint_of_the_rests)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;
	struct remappr_joy_suggest s;

	sweep(&c);
	/* Let go from below it stops high, from above it stops low. */
	hold(&c, 2050);
	at(&c, 100);
	hold(&c, 1940);
	zassert_true(remappr_joy_calib_centre(&c, 1940));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	zassert_equal(cal.centre, 1995, "between the rests, got %d", cal.centre);
	zassert_equal(cal.fuzz, 18, "the rests' jitter");
	remappr_joy_calib_suggest(&c, &cal, &s);
	/* Each rest 55 counts off, jitter 9: 64 of ~2000 = 3.2 % -> 4 + 1. On the
	 * CENTRE reading alone the far rest would sit 110 counts off (7 %). */
	zassert_equal(s.inner_pct, 5, "got %u", s.inner_pct);
}

ZTEST(joystick_calib, test_a_far_hold_is_not_a_rest)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;

	sweep(&c);
	hold(&c, 2500); /* 25 %: a half push, not a rest */
	at(&c, 3900);
	hold(&c, 2000);
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	zassert_equal(cal.centre, 2000);
}

ZTEST(joystick_calib, test_a_hold_is_where_it_settled)
{
	struct remappr_joy_calib c;

	sweep(&c);
	/* Let go, it creeps back 30 counts over 150 ms, then sits jittering 5
	 * counts either way around 2008: all one still window. */
	for (int16_t raw = 2040; raw > 2010; raw--) {
		at(&c, raw);
	}
	hold_noisy(&c, 2008, 5);
	zassert_equal(c.holds, 1);
	zassert_equal(c.hold[0], 2008, "where it settled, got %d", c.hold[0]);
	zassert_equal(c.spread[0], 10, "its jitter, not the creep, got %u",
		      c.spread[0]);
}

ZTEST(joystick_calib, test_jitter_is_timed_from_settling)
{
	struct remappr_joy_calib c;

	sweep(&c);
	hold_noisy(&c, 2008, 5);
	hold_noisy(&c, 2008, 5); /* rests on: 400 ms in all */
	at(&c, 2025);		 /* a rare spike, long after it settled */
	zassert_equal(c.holds, 1);
	zassert_equal(c.jitter[0], 10, "the first 150 ms, got %u", c.jitter[0]);
	zassert_equal(c.spread[0], 22, "everywhere it went, got %u", c.spread[0]);
}

ZTEST(joystick_calib, test_noise_filter_is_the_typical_rest)
{
	struct remappr_joy_calib c;
	struct remappr_joy_cal cal;

	sweep(&c);
	hold_noisy(&c, 2000, 6);  /* spread 12 */
	at(&c, 3900);
	hold_noisy(&c, 2020, 15); /* 30: a jumpy one */
	at(&c, 100);
	hold_noisy(&c, 1990, 7);  /* 14 */
	zassert_true(remappr_joy_calib_centre(&c, 1990));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	zassert_equal(cal.fuzz, 14, "the median, got %u", cal.fuzz);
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
	zassert_equal(cal.centre, 2010);
	remappr_joy_calib_suggest(&c, &cal, &s);
	zassert_equal(s.inner_pct, 4, "worst rest 2.5 %% + jitter, + 1, got %u",
		      s.inner_pct);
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
	zassert_equal(s.inner_pct, 2, "rested on the centre: its jitter + 1 %%");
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
	hold(&c, 2240);	/* 12 % off centre either way: still rests */
	hold(&c, 1760);
	hold(&c, 2420);	/* 21 %: what once suggested inner 21 %, now ignored */
	hold(&c, 3820);	/* 91 %: the weakest end */
	hold(&c, 3500);	/* 75 %: short of an end, ignored */
	hold(&c, 2000);
	zassert_true(remappr_joy_calib_centre(&c, 2000));
	zassert_equal(remappr_joy_calib_finish(&c, &cal), REMAPPR_JOY_CALIB_OK);
	zassert_equal(cal.centre, 2000);
	remappr_joy_calib_suggest(&c, &cal, &s);
	zassert_equal(s.inner_pct, 14, "12 %% + jitter, + 1, got %u", s.inner_pct);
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

/* ---- a radial stick -------------------------------------------------------- */

static const struct remappr_joy_cal ref = {.min = 0, .centre = 2000, .max = 4000};

/* The middle of each rim direction, x 1000: cos and sin of 11.25 + 22.5 k. */
static const int16_t way[REMAPPR_JOY_RIM_SECTORS][2] = {
	{981, 195}, {831, 556}, {556, 831}, {195, 981},
	{-195, 981}, {-556, 831}, {-831, 556}, {-981, 195},
	{-981, -195}, {-831, -556}, {-556, -831}, {-195, -981},
	{195, -981}, {556, -831}, {831, -556}, {981, -195},
};

/* Push the stick @p pct % of the way out in direction @p k. */
static void push(struct remappr_joy_rim *rim, unsigned int k, int pct)
{
	const struct remappr_joy_cal *refs[2] = {&ref, &ref};
	int16_t raw[2] = {
		(int16_t)(2000 + way[k][0] * pct * 2 / 100),
		(int16_t)(2000 + way[k][1] * pct * 2 / 100),
	};

	remappr_joy_rim_sample(rim, raw, refs);
}

ZTEST(joystick_calib, test_rim_keeps_the_furthest_each_way)
{
	struct remappr_joy_rim rim;

	remappr_joy_rim_reset(&rim);
	push(&rim, 0, 50);
	push(&rim, 0, 92);
	push(&rim, 0, 60);
	push(&rim, 4, 95);
	zassert_equal(rim.x[0], 3805);
	zassert_equal(rim.y[0], 2358);
	zassert_true(rim.dist2[4] > 0U);
	zassert_equal(rim.dist2[1], 0U, "never pushed that way");
}

/* Two captures of one stick, each let go from both sides: X rests 3 % off
 * either way, Y 2.5 %, so both finish centred on 2000. */
static void stick(struct remappr_joy_calib *x, struct remappr_joy_calib *y,
		  struct remappr_joy_cal cal[2])
{
	sweep(x);
	sweep_now(y);
	hold(x, 2060);
	at(x, 100);
	hold(x, 1940);
	zassert_true(remappr_joy_calib_centre(x, 1940));
	hold(y, 2050);
	at(y, 100);
	hold(y, 1950);
	zassert_true(remappr_joy_calib_centre(y, 1950));
	zassert_equal(remappr_joy_calib_finish(x, &cal[0]), REMAPPR_JOY_CALIB_OK);
	zassert_equal(remappr_joy_calib_finish(y, &cal[1]), REMAPPR_JOY_CALIB_OK);
	zassert_equal(cal[0].centre, 2000);
	zassert_equal(cal[1].centre, 2000);
}

ZTEST(joystick_calib, test_stick_suggestion_is_radial)
{
	struct remappr_joy_calib x;
	struct remappr_joy_calib y;
	struct remappr_joy_cal cal[2];
	struct remappr_joy_rim rim;
	struct remappr_joy_suggest s;
	struct remappr_joy_suggest axial;

	/* Round the rim at 95 %, but the gate's weakest direction (0) at 92 %
	 * and one direction (8) never swept past 60 %. */
	static const int reach[REMAPPR_JOY_RIM_SECTORS] = {
		92, 95, 95, 95, 95, 95, 95, 95, 60, 95, 95, 95, 95, 95, 95, 95,
	};

	stick(&x, &y, cal);
	remappr_joy_rim_reset(&rim);
	for (unsigned int k = 0; k < REMAPPR_JOY_RIM_SECTORS; k++) {
		push(&rim, k, reach[k]);
	}

	const struct remappr_joy_calib *c[2] = {&x, &y};
	const struct remappr_joy_cal *k[2] = {&cal[0], &cal[1]};

	remappr_joy_calib_suggest_stick(c, k, &rim, &s);
	remappr_joy_calib_suggest(&x, &cal[0], &axial);
	/* X 69 counts (3.45 %), Y 59 (2.95 %): 4.54 % from centre as one. */
	zassert_equal(s.inner_pct, 6, "got %u", s.inner_pct);
	zassert_equal(axial.inner_pct, 5, "X alone, got %u", axial.inner_pct);
	zassert_equal(s.outer_pct, 9, "100 - 92 + 1, got %u", s.outer_pct);
}

ZTEST(joystick_calib, test_stick_without_a_rim_has_no_outer)
{
	struct remappr_joy_calib x;
	struct remappr_joy_calib y;
	struct remappr_joy_cal cal[2];
	struct remappr_joy_rim rim;
	struct remappr_joy_suggest s;

	stick(&x, &y, cal);
	remappr_joy_rim_reset(&rim);

	const struct remappr_joy_calib *c[2] = {&x, &y};
	const struct remappr_joy_cal *k[2] = {&cal[0], &cal[1]};

	remappr_joy_calib_suggest_stick(c, k, &rim, &s);
	zassert_equal(s.inner_pct, 6);
	zassert_equal(s.outer_pct, REMAPPR_JOY_SUGGEST_NONE);
}

ZTEST_SUITE(joystick_calib, NULL, NULL, NULL, NULL, NULL);
