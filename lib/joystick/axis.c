/*
 * Remappr joystick — one analog input from raw counts to a report value
 * (docs/input-layout-joystick-plan.md §4): calibration, deadzone, response
 * curve, invert. Pure C, integer math; see include/remappr/joystick.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: Dispatch Map (Tier 0) — applied — the response curve id indexes a const table of shaping functions

#include <stddef.h>

#include <remappr/joystick.h>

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

int16_t remappr_joy_shape(int16_t n, const struct remappr_joy_axis_cfg *cfg)
{
	int32_t mag = (n < 0) ? -(int32_t)n : n;
	size_t c = (cfg->curve < sizeof(curves) / sizeof(curves[0])) ? cfg->curve : 0U;
	int32_t t = curves[c](deadzone(clamp_full(mag), cfg));
	int32_t v = (n < 0) ? -t : t;

	if (cfg->flags & REMAPPR_JOY_AXIS_FLAG_INVERT) {
		v = -v;
	}
	return (int16_t)v;
}

int16_t remappr_joy_axis_value(int16_t raw, const struct remappr_joy_cal *cal,
			       const struct remappr_joy_axis_cfg *cfg)
{
	return remappr_joy_shape(remappr_joy_normalize(raw, cal), cfg);
}
