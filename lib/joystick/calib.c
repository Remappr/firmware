/*
 * Remappr joystick — calibration capture (docs/input-layout-joystick-plan.md
 * §4, CALIBRATE): begin, sweep the stick to its ends, let it rest, centre,
 * finish. The capture tracks the widest raw range seen; finish needs a centre
 * and REMAPPR_JOY_CAL_MIN_SPAN counts on each side of it. Along the way it
 * notes where the stick is held still, and those holds suggest the inner and
 * outer deadzones (remappr_joy_calib_suggest). Pure C; see
 * include/remappr/joystick.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — a capture record with guard-clause steps and a hold tracker; too small for State.

#include <string.h>

#include <remappr/joystick.h>

/* Start a still window at @p raw, opened at @p now_ms. */
static void window_start(struct remappr_joy_calib *c, int16_t raw,
			 uint32_t now_ms)
{
	c->win_lo = raw;
	c->win_hi = raw;
	c->win_start = now_ms;
	c->held = false;
}

static void hold_record(struct remappr_joy_calib *c, int16_t at)
{
	c->hold[c->next_hold] = at;
	c->next_hold = (uint8_t)((c->next_hold + 1U) % REMAPPR_JOY_CALIB_HOLDS);
	if (c->holds < REMAPPR_JOY_CALIB_HOLDS) {
		c->holds++;
	}
}

/* The still window, once it has lasted SETTLE_MS, is one hold. */
static void hold_check(struct remappr_joy_calib *c, uint32_t now_ms)
{
	if (c->held || now_ms - c->win_start < REMAPPR_JOY_SETTLE_MS) {
		return;
	}
	hold_record(c, (int16_t)(((int32_t)c->win_lo + c->win_hi) / 2));
	c->held = true;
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
}

/* Widen the captured range by @p raw. */
static void widen(struct remappr_joy_calib *c, int16_t raw)
{
	c->min = (raw < c->min) ? raw : c->min;
	c->max = (raw > c->max) ? raw : c->max;
}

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
	c->centre = raw;
	c->centred = true;
	return true;
}

int remappr_joy_calib_finish(struct remappr_joy_calib *c, struct remappr_joy_cal *out)
{
	if (!c->active || !c->centred) {
		return REMAPPR_JOY_CALIB_NOT_READY;
	}
	if ((int32_t)c->centre - c->min < REMAPPR_JOY_CAL_MIN_SPAN ||
	    (int32_t)c->max - c->centre < REMAPPR_JOY_CAL_MIN_SPAN) {
		return REMAPPR_JOY_CALIB_TOO_NARROW;
	}
	out->min = c->min;
	out->centre = c->centre;
	out->max = c->max;
	c->active = false;
	return REMAPPR_JOY_CALIB_OK;
}

void remappr_joy_calib_cancel(struct remappr_joy_calib *c)
{
	memset(c, 0, sizeof(*c));
}

/* How far @p at sits from the centre, in hundredths of its side, rounded
 * @p up or down. */
static uint32_t side_pct(const struct remappr_joy_cal *cal, int16_t at, bool up)
{
	int32_t d = (int32_t)at - cal->centre;
	uint32_t dist = (uint32_t)(d < 0 ? -d : d);
	uint32_t side = (uint32_t)(d < 0 ? (int32_t)cal->centre - cal->min
					 : (int32_t)cal->max - cal->centre);

	if (side == 0U) {
		return 0U;
	}
	return (dist * 100U + (up ? side - 1U : 0U)) / side;
}

void remappr_joy_calib_suggest(const struct remappr_joy_calib *c,
			       const struct remappr_joy_cal *cal,
			       struct remappr_joy_suggest *out)
{
	uint32_t rest = 0U;
	uint32_t reach = 100U;
	bool rested = false;
	bool pushed = false;

	for (uint8_t i = 0; i < c->holds; i++) {
		uint32_t near = side_pct(cal, c->hold[i], true);
		uint32_t far = side_pct(cal, c->hold[i], false);

		if (near <= REMAPPR_JOY_REST_BAND_PCT) {
			rest = (near > rest) ? near : rest;
			rested = true;
		} else if (far >= REMAPPR_JOY_EDGE_BAND_PCT) {
			reach = (far < reach) ? far : reach;
			pushed = true;
		}
	}
	out->inner_pct = rested ? (uint8_t)(rest + 1U) : REMAPPR_JOY_SUGGEST_NONE;
	out->outer_pct = pushed ? (uint8_t)(100U - reach + 1U)
				: REMAPPR_JOY_SUGGEST_NONE;
}
