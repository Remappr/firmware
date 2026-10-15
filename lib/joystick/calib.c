/*
 * Remappr joystick — calibration capture (docs/input-layout-joystick-plan.md
 * §4, CALIBRATE): begin, sweep the stick to its ends, let it rest, centre,
 * finish. The capture tracks the widest raw range seen; finish needs a centre
 * and REMAPPR_JOY_CAL_MIN_SPAN counts on each side of it. Pure C; see
 * include/remappr/joystick.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — a two-flag capture record with guard-clause steps; too small for State.

#include <string.h>

#include <remappr/joystick.h>

void remappr_joy_calib_begin(struct remappr_joy_calib *c, int16_t raw)
{
	memset(c, 0, sizeof(*c));
	c->active = true;
	c->min = raw;
	c->max = raw;
}

void remappr_joy_calib_sample(struct remappr_joy_calib *c, int16_t raw)
{
	if (!c->active) {
		return;
	}
	c->min = (raw < c->min) ? raw : c->min;
	c->max = (raw > c->max) ? raw : c->max;
}

bool remappr_joy_calib_centre(struct remappr_joy_calib *c, int16_t raw)
{
	if (!c->active) {
		return false;
	}
	remappr_joy_calib_sample(c, raw);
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
