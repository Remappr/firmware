/*
 * Remappr joystick — calibration capture (docs/plans/input-layout-joystick-plan.md
 * §4, CALIBRATE): begin, sweep the stick round its rim, let it go from each
 * side, centre, finish. The capture tracks the widest raw range seen and
 * notes where the stick is held still. Finish takes the midpoint of the
 * rests as the centre (one reading carries the side the stick came back
 * from), needs REMAPPR_JOY_CAL_MIN_SPAN counts on each side of it and sizes
 * the noise filter from the rests' jitter. The holds suggest the deadzones
 * (remappr_joy_calib_suggest), a radial stick's rim its outer one
 * (remappr_joy_calib_suggest_stick). Pure C; see lib/joystick/include/remappr/joystick.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — a capture record with guard-clause steps, a hold tracker and a rim table; too small for State.

#include <string.h>

#include <remappr/joystick.h>

#include "joy_isqrt.h"

#define FULL REMAPPR_JOY_VALUE_MAX
/* A rest's distance from the centre, in ten-thousandths of its side. */
#define PART 10000U

static int16_t mid(int16_t lo, int16_t hi)
{
	return (int16_t)(((int32_t)lo + hi) / 2);
}

static uint32_t dist(int16_t a, int16_t b)
{
	int32_t d = (int32_t)a - b;

	return (uint32_t)(d < 0 ? -d : d);
}

/* @p num / @p den in @p unit parts, rounded up (0 for an empty side). */
static uint32_t parts_up(uint32_t num, uint32_t den, uint32_t unit)
{
	return den ? (num * unit + den - 1U) / den : 0U;
}

static uint32_t parts_down(uint32_t num, uint32_t den, uint32_t unit)
{
	return den ? num * unit / den : 0U;
}

/* ---- still windows and holds ---------------------------------------------- */

/* Start a still window at @p raw, opened at @p now_ms. */
static void window_start(struct remappr_joy_calib *c, int16_t raw,
			 uint32_t now_ms)
{
	c->win_lo = raw;
	c->win_hi = raw;
	c->win_last = raw;
	c->win_start = now_ms;
	c->held = false;
}

/* How much the reading has moved since it settled. */
static uint8_t settled_spread(const struct remappr_joy_calib *c)
{
	return (uint8_t)((int32_t)c->set_hi - c->set_lo);
}

static void hold_record(struct remappr_joy_calib *c)
{
	c->hold[c->next_hold] = mid(c->set_lo, c->set_hi);
	c->spread[c->next_hold] = settled_spread(c);
	c->jitter[c->next_hold] = settled_spread(c);
	c->next_hold = (uint8_t)((c->next_hold + 1U) % REMAPPR_JOY_CALIB_HOLDS);
	if (c->holds < REMAPPR_JOY_CALIB_HOLDS) {
		c->holds++;
	}
}

/* The still window, once it has lasted SETTLE_MS, is one hold: where the
 * stick is now, and from here on where it settles. */
static void hold_check(struct remappr_joy_calib *c, uint32_t now_ms)
{
	if (c->held || now_ms - c->win_start < REMAPPR_JOY_SETTLE_MS) {
		return;
	}
	c->set_lo = c->win_last;
	c->set_hi = c->win_last;
	c->set_start = now_ms;
	hold_record(c);
	c->held = true;
}

/* A held window's reading @p raw at @p now_ms widens where it settled, and
 * moves its hold (the latest) with it; for its first SETTLE_MS, its jitter
 * too. */
static void hold_follow(struct remappr_joy_calib *c, int16_t raw,
			uint32_t now_ms)
{
	uint8_t last = (uint8_t)((c->next_hold + REMAPPR_JOY_CALIB_HOLDS - 1U) %
				 REMAPPR_JOY_CALIB_HOLDS);

	if (!c->held) {
		return;
	}
	c->set_lo = (raw < c->set_lo) ? raw : c->set_lo;
	c->set_hi = (raw > c->set_hi) ? raw : c->set_hi;
	c->hold[last] = mid(c->set_lo, c->set_hi);
	c->spread[last] = settled_spread(c);
	if (now_ms - c->set_start < REMAPPR_JOY_SETTLE_MS) {
		c->jitter[last] = settled_spread(c);
	}
}

/* Grow the still window by @p raw, or close it and start a new one when the
 * reading leaves the settle band. A window that lasted SETTLE_MS before it
 * closed is a hold even if no tick saw it. */
static void hold_track(struct remappr_joy_calib *c, int16_t raw,
		       uint32_t now_ms)
{
	int16_t lo = (raw < c->win_lo) ? raw : c->win_lo;
	int16_t hi = (raw > c->win_hi) ? raw : c->win_hi;

	hold_check(c, now_ms);
	if ((int32_t)hi - lo > REMAPPR_JOY_SETTLE_DELTA) {
		window_start(c, raw, now_ms);
		return;
	}
	c->win_lo = lo;
	c->win_hi = hi;
	c->win_last = raw;
	hold_follow(c, raw, now_ms);
}

/* Widen the captured range by @p raw. */
static void widen(struct remappr_joy_calib *c, int16_t raw)
{
	c->min = (raw < c->min) ? raw : c->min;
	c->max = (raw > c->max) ? raw : c->max;
}

/* ---- rests and ends -------------------------------------------------------- */

/* The span of @p cal's side that @p at lies on. */
static uint32_t side_of(const struct remappr_joy_cal *cal, int16_t at)
{
	return (at < cal->centre) ? dist(cal->centre, cal->min)
				  : dist(cal->max, cal->centre);
}

static bool is_rest(const struct remappr_joy_cal *cal, int16_t at)
{
	return parts_up(dist(at, cal->centre), side_of(cal, at), 100U) <=
	       REMAPPR_JOY_REST_BAND_PCT;
}

/* How far @p at lies from the centre, % of its side, rounded down. */
static uint32_t reach_pct(const struct remappr_joy_cal *cal, int16_t at)
{
	return parts_down(dist(at, cal->centre), side_of(cal, at), 100U);
}

/* Where the rests around @p guess lie (the guess among them), and their
 * typical jitter. */
struct rest_span {
	int16_t lo;
	int16_t hi;
	uint8_t jitter;
};

/* The lower median of the @p n values in @p v (sorted in place), 0 for none. */
static uint8_t lower_median(uint8_t *v, uint8_t n)
{
	for (uint8_t i = 1; i < n; i++) {
		uint8_t x = v[i];
		uint8_t j = i;

		for (; j > 0 && v[j - 1U] > x; j--) {
			v[j] = v[j - 1U];
		}
		v[j] = x;
	}
	return n ? v[(n - 1U) / 2U] : 0U;
}

static void rests_of(const struct remappr_joy_calib *c,
		     const struct remappr_joy_cal *guess, struct rest_span *out)
{
	uint8_t jitter[REMAPPR_JOY_CALIB_HOLDS];
	uint8_t measured = 0U;

	out->lo = guess->centre;
	out->hi = guess->centre;
	for (uint8_t i = 0; i < c->holds; i++) {
		int16_t at = c->hold[i];

		if (!is_rest(guess, at)) {
			continue;
		}
		out->lo = (at < out->lo) ? at : out->lo;
		out->hi = (at > out->hi) ? at : out->hi;
		/* A hold left as soon as it was taken measured no jitter. */
		if (c->jitter[i] > 0U) {
			jitter[measured++] = c->jitter[i];
		}
	}
	out->jitter = lower_median(jitter, measured);
}

/* The furthest rest from @p cal's centre, its jitter included, in PART of
 * its side (0 when none). False when there is no rest. */
static bool furthest_rest(const struct remappr_joy_calib *c,
			  const struct remappr_joy_cal *cal, uint32_t *out)
{
	bool rested = false;

	*out = 0U;
	for (uint8_t i = 0; i < c->holds; i++) {
		int16_t at = c->hold[i];
		uint32_t d = dist(at, cal->centre) + (c->spread[i] + 1U) / 2U;
		uint32_t part = parts_up(d, side_of(cal, at), PART);

		if (!is_rest(cal, at)) {
			continue;
		}
		*out = (part > *out) ? part : *out;
		rested = true;
	}
	return rested;
}

/* The weakest end, % of its side. False when no hold reached an end. */
static bool weakest_end(const struct remappr_joy_calib *c,
			const struct remappr_joy_cal *cal, uint32_t *out)
{
	bool pushed = false;

	*out = 100U;
	for (uint8_t i = 0; i < c->holds; i++) {
		uint32_t reach = reach_pct(cal, c->hold[i]);

		if (reach < REMAPPR_JOY_EDGE_BAND_PCT) {
			continue;
		}
		*out = (reach < *out) ? reach : *out;
		pushed = true;
	}
	return pushed;
}

/* An inner deadzone covering @p part (PART of a side): whole %, + 1 %. */
static uint8_t inner_of(uint32_t part)
{
	return (uint8_t)((part + PART / 100U - 1U) / (PART / 100U) + 1U);
}

/* The outer deadzone that reads @p reach % (and anything past it) as full. */
static uint8_t outer_of(uint32_t reach)
{
	return (uint8_t)(100U - reach + 1U);
}

/* ---- the capture ----------------------------------------------------------- */

void remappr_joy_calib_begin(struct remappr_joy_calib *c, int16_t raw,
			     uint32_t now_ms)
{
	memset(c, 0, sizeof(*c));
	c->active = true;
	c->min = raw;
	c->max = raw;
	window_start(c, raw, now_ms);
}

void remappr_joy_calib_sample(struct remappr_joy_calib *c, int16_t raw,
			      uint32_t now_ms)
{
	if (!c->active) {
		return;
	}
	widen(c, raw);
	hold_track(c, raw, now_ms);
}

void remappr_joy_calib_tick(struct remappr_joy_calib *c, uint32_t now_ms)
{
	if (c->active) {
		hold_check(c, now_ms);
	}
}

bool remappr_joy_calib_centre(struct remappr_joy_calib *c, int16_t raw)
{
	if (!c->active) {
		return false;
	}
	widen(c, raw);
	c->centre = c->held ? mid(c->set_lo, c->set_hi) : raw;
	c->centred = true;
	return true;
}

int remappr_joy_calib_finish(struct remappr_joy_calib *c, struct remappr_joy_cal *out)
{
	struct remappr_joy_cal guess = {.min = c->min, .centre = c->centre, .max = c->max};
	struct rest_span rests;
	int16_t centre;

	if (!c->active || !c->centred) {
		return REMAPPR_JOY_CALIB_NOT_READY;
	}
	rests_of(c, &guess, &rests);
	centre = mid(rests.lo, rests.hi);
	if ((int32_t)centre - c->min < REMAPPR_JOY_CAL_MIN_SPAN ||
	    (int32_t)c->max - centre < REMAPPR_JOY_CAL_MIN_SPAN) {
		return REMAPPR_JOY_CALIB_TOO_NARROW;
	}
	*out = (struct remappr_joy_cal){
		.min = c->min,
		.centre = centre,
		.max = c->max,
		.fuzz = rests.jitter,
	};
	c->centre = centre;
	c->active = false;
	return REMAPPR_JOY_CALIB_OK;
}

void remappr_joy_calib_cancel(struct remappr_joy_calib *c)
{
	memset(c, 0, sizeof(*c));
}

void remappr_joy_calib_suggest(const struct remappr_joy_calib *c,
			       const struct remappr_joy_cal *cal,
			       struct remappr_joy_suggest *out)
{
	uint32_t rest;
	uint32_t reach;

	out->inner_pct = furthest_rest(c, cal, &rest) ? inner_of(rest)
						      : REMAPPR_JOY_SUGGEST_NONE;
	out->outer_pct = weakest_end(c, cal, &reach) ? outer_of(reach)
						     : REMAPPR_JOY_SUGGEST_NONE;
}

/* ---- a radial stick's rim -------------------------------------------------- */

/* tan 22.5, 45 and 67.5 degrees, x 10000: the steps within a quadrant. */
static const int32_t quarter_steps[] = {4142, 10000, 24142};

/* The direction of (x, y), counted in REMAPPR_JOY_RIM_SECTORS steps from +x
 * towards +y. The centre itself is direction 0. */
static uint8_t rim_sector(int32_t x, int32_t y)
{
	uint8_t q = 0U;
	uint8_t s = 0U;

	/* Turn it back a quarter at a time into the first quadrant. */
	while (q < 4U && !(x > 0 && y >= 0)) {
		int32_t t = x;

		x = y;
		y = -t;
		q++;
	}
	if (q == 4U) {
		return 0U;
	}
	while (s < 3U && y * 10000 >= x * quarter_steps[s]) {
		s++;
	}
	return (uint8_t)(q * 4U + s);
}

static uint32_t dist2(int32_t x, int32_t y)
{
	return (uint32_t)(x * x) + (uint32_t)(y * y);
}

void remappr_joy_rim_reset(struct remappr_joy_rim *rim)
{
	memset(rim, 0, sizeof(*rim));
}

void remappr_joy_rim_sample(struct remappr_joy_rim *rim, const int16_t raw[2],
			    const struct remappr_joy_cal *const ref[2])
{
	int32_t x = remappr_joy_normalize(raw[0], ref[0]);
	int32_t y = remappr_joy_normalize(raw[1], ref[1]);
	uint32_t d2 = dist2(x, y);
	uint8_t s = rim_sector(x, y);

	if (d2 <= rim->dist2[s]) {
		return;
	}
	rim->x[s] = raw[0];
	rim->y[s] = raw[1];
	rim->dist2[s] = d2;
}

/* The weakest rim direction swept, % of full against @p cal (capped at 100).
 * False when none was. */
static bool weakest_rim(const struct remappr_joy_rim *rim,
			const struct remappr_joy_cal *const cal[2], uint32_t *out)
{
	bool swept = false;

	*out = 100U;
	for (uint8_t s = 0; s < REMAPPR_JOY_RIM_SECTORS; s++) {
		int32_t x = remappr_joy_normalize(rim->x[s], cal[0]);
		int32_t y = remappr_joy_normalize(rim->y[s], cal[1]);
		uint32_t pct = joy_isqrt(dist2(x, y)) * 100U / FULL;

		if (rim->dist2[s] == 0U || pct < REMAPPR_JOY_RIM_MIN_PCT) {
			continue;
		}
		pct = (pct > 100U) ? 100U : pct;
		*out = (pct < *out) ? pct : *out;
		swept = true;
	}
	return swept;
}

void remappr_joy_calib_suggest_stick(const struct remappr_joy_calib *const c[2],
				     const struct remappr_joy_cal *const cal[2],
				     const struct remappr_joy_rim *rim,
				     struct remappr_joy_suggest *out)
{
	uint32_t part[2];
	bool rested_x = furthest_rest(c[0], cal[0], &part[0]);
	bool rested_y = furthest_rest(c[1], cal[1], &part[1]);
	uint32_t sum = part[0] * part[0] + part[1] * part[1];
	uint32_t part_xy = joy_isqrt(sum);
	uint32_t reach;

	/* Rounded up: the two furthest rests as one distance. */
	part_xy += (part_xy * part_xy < sum) ? 1U : 0U;
	out->inner_pct = (rested_x || rested_y) ? inner_of(part_xy)
						: REMAPPR_JOY_SUGGEST_NONE;
	out->outer_pct = weakest_rim(rim, cal, &reach) ? outer_of(reach)
						       : REMAPPR_JOY_SUGGEST_NONE;
}
