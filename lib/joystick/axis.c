/*
 * Remappr joystick — one analog input from raw counts to a report value
 * (docs/plans/input-layout-joystick-plan.md §4): noise filter, calibration,
 * deadzone, response curve, invert; a radial stick's two inputs shaped on
 * their shared distance from centre. Pure C, integer math; see
 * lib/joystick/include/remappr/joystick.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — the response curve id indexes a const table of shaping functions

#include <stddef.h>

#include <remappr/joystick.h>

#include "joy_isqrt.h"

#define FULL REMAPPR_JOY_VALUE_MAX

void remappr_joy_axis_defaults(struct remappr_joy_axis_cfg *cfg, uint8_t input)
{
	cfg->out_axis = (input < REMAPPR_GAMEPAD_AXES) ? input : REMAPPR_JOY_AXIS_OFF;
	cfg->flags = 0U;
	cfg->curve = REMAPPR_JOY_CURVE_LINEAR;
	cfg->inner_pct = 0U;
	cfg->outer_pct = 0U;
}

bool remappr_joy_axis_cfg_ok(const struct remappr_joy_axis_cfg *cfg)
{
	if (cfg->out_axis >= REMAPPR_GAMEPAD_AXES &&
	    cfg->out_axis != REMAPPR_JOY_AXIS_OFF) {
		return false;
	}
	return cfg->curve <= REMAPPR_JOY_CURVE_LAST &&
	       (unsigned int)cfg->inner_pct + cfg->outer_pct < 100U;
}

bool remappr_joy_cal_ok(const struct remappr_joy_cal *cal)
{
	return cal->min < cal->centre && cal->centre < cal->max;
}

static int32_t clamp_full(int32_t v)
{
	if (v > FULL) {
		return FULL;
	}
	return (v < -FULL) ? -FULL : v;
}

int16_t remappr_joy_normalize(int16_t raw, const struct remappr_joy_cal *cal)
{
	int32_t d = (int32_t)raw - cal->centre;
	int32_t span = (d >= 0) ? (int32_t)cal->max - cal->centre
				: (int32_t)cal->centre - cal->min;

	if (span <= 0) {
		return 0;
	}
	return (int16_t)clamp_full(d * FULL / span);
}

/* ---- response curves on t = 0..FULL --------------------------------------- */

static int32_t curve_linear(int32_t t)
{
	return t;
}

static int32_t curve_aggressive(int32_t t)
{
	int32_t u = FULL - t;

	return FULL - u * u / FULL;
}

static int32_t curve_relaxed(int32_t t)
{
	return t * t / FULL;
}

static int32_t curve_precise(int32_t t)
{
	return (t * t / FULL) * t / FULL;
}

static int32_t (*const curves[])(int32_t t) = {
	[REMAPPR_JOY_CURVE_LINEAR] = curve_linear,
	[REMAPPR_JOY_CURVE_AGGRESSIVE] = curve_aggressive,
	[REMAPPR_JOY_CURVE_RELAXED] = curve_relaxed,
	[REMAPPR_JOY_CURVE_PRECISE] = curve_precise,
};

/* |n| through the deadzones: 0 inside the inner one, full in the outer band,
 * the rest stretched across 0..FULL. */
static int32_t deadzone(int32_t mag, const struct remappr_joy_axis_cfg *cfg)
{
	int32_t inner = (int32_t)cfg->inner_pct * FULL / 100;
	int32_t outer = FULL - (int32_t)cfg->outer_pct * FULL / 100;

	if (mag <= inner) {
		return 0;
	}
	if (mag >= outer || outer <= inner) {
		return FULL;
	}
	return (mag - inner) * FULL / (outer - inner);
}

/* A magnitude 0..FULL through the deadzones and the curve. */
static int32_t shaped(int32_t mag, const struct remappr_joy_axis_cfg *cfg)
{
	size_t c = (cfg->curve < sizeof(curves) / sizeof(curves[0])) ? cfg->curve : 0U;

	return curves[c](deadzone(clamp_full(mag), cfg));
}

static int32_t inverted(int32_t v, const struct remappr_joy_axis_cfg *cfg)
{
	return (cfg->flags & REMAPPR_JOY_AXIS_FLAG_INVERT) ? -v : v;
}

int16_t remappr_joy_shape(int16_t n, const struct remappr_joy_axis_cfg *cfg)
{
	int32_t mag = (n < 0) ? -(int32_t)n : n;
	int32_t t = shaped(mag, cfg);

	return (int16_t)inverted((n < 0) ? -t : t, cfg);
}

int16_t remappr_joy_axis_value(int16_t raw, const struct remappr_joy_cal *cal,
			       const struct remappr_joy_axis_cfg *cfg)
{
	return remappr_joy_shape(remappr_joy_normalize(raw, cal), cfg);
}

void remappr_joy_shape_stick(const int16_t n[2],
			     const struct remappr_joy_axis_cfg *const cfg[2],
			     int16_t out[2])
{
	uint32_t d2 = (uint32_t)((int32_t)n[0] * n[0]) +
		      (uint32_t)((int32_t)n[1] * n[1]);
	int32_t dist = (int32_t)joy_isqrt(d2);

	for (size_t k = 0; k < 2U; k++) {
		/* Each axis keeps its share of the shaped distance. */
		int32_t v = (dist == 0) ? 0 : (int32_t)n[k] * shaped(dist, cfg[k]) / dist;

		out[k] = (int16_t)clamp_full(inverted(v, cfg[k]));
	}
}

int16_t remappr_joy_defuzz(int16_t held, int16_t raw, uint16_t fuzz)
{
	int32_t d = (int32_t)raw - held;
	int32_t a = (d < 0) ? -d : d;
	int32_t f = fuzz;

	if (f == 0 || a >= 2 * f) {
		return raw;
	}
	if (2 * a < f) {
		return held;
	}
	if (a < f) {
		return (int16_t)((3 * (int32_t)held + raw) / 4);
	}
	return (int16_t)(((int32_t)held + raw) / 2);
}
