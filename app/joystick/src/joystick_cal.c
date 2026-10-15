/*
 * Remappr joystick — the unit's calibration (input-layout plan §4, CALIBRATE).
 *
 * Each analog input is read against {raw min, centre, max}. The board's
 * default is the driver's output range with the centre halfway; a capture
 * (begin, sweep, centre, finish) replaces it. Calibration belongs to the stick,
 * not to a config: it is stored under its own settings key, so a COMMIT never
 * resets it, and RESET goes back to the board default.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: Dispatch Map (Tier 0) — applied — CALIBRATE step ids index a const table of per-step handlers over the selected inputs

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "joystick_app.h"

LOG_MODULE_DECLARE(remappr_joystick_cfg);

/* The stored record: one calibration per input. */
struct cal_record {
	uint8_t count;
	uint8_t reserved;
	struct remappr_joy_cal cal[REMAPPR_JOY_INPUTS_MAX];
};

static struct remappr_joy_cal cal[REMAPPR_JOY_INPUTS_MAX];
static struct remappr_joy_calib capture[REMAPPR_JOY_INPUTS_MAX];

const struct remappr_joy_cal *joystick_cal(uint8_t input)
{
	return &cal[input < REMAPPR_JOY_INPUTS_MAX ? input : 0];
}

void joystick_cal_sample(uint8_t input, int16_t raw)
{
	if (input < REMAPPR_JOY_INPUTS_MAX) {
		remappr_joy_calib_sample(&capture[input], raw, k_uptime_get_32());
	}
}

void joystick_cal_tick(void)
{
	uint32_t now = k_uptime_get_32();

	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		remappr_joy_calib_tick(&capture[i], now);
	}
}

static void defaults(void)
{
	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		cal[i] = joystick_default_cal(i);
	}
}

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define CAL_KEY "remappr/joy/cal"

/* A stored record fits this board: its input count and every range sane. */
static bool record_ok(const struct cal_record *r)
{
	if (r->count != joystick_input_count()) {
		return false;
	}
	for (uint8_t i = 0; i < r->count; i++) {
		if (!remappr_joy_cal_ok(&r->cal[i])) {
			return false;
		}
	}
	return true;
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb,
		   void *cb_arg, void *param)
{
	struct cal_record r;

	ARG_UNUSED(param);
	if (strcmp(key, "cal") != 0 || len != sizeof(r)) {
		return 0;
	}
	if (read_cb(cb_arg, &r, sizeof(r)) == (ssize_t)sizeof(r) && record_ok(&r)) {
		memcpy(cal, r.cal, r.count * sizeof(r.cal[0]));
	}
	return 0;
}

static void load(void)
{
	int err = settings_subsys_init();

	if (err == 0) {
		err = settings_load_subtree_direct("remappr/joy", load_cb, NULL);
	}
	if (err) {
		LOG_WRN("Calibration not loaded (%d)", err);
	}
}

static int store(void)
{
	struct cal_record r = {.count = joystick_input_count()};

	memcpy(r.cal, cal, sizeof(r.cal));
	return settings_save_one(CAL_KEY, &r, sizeof(r));
}
#else
static void load(void)
{
}

static int store(void)
{
	return 0;
}
#endif /* CONFIG_SETTINGS */

void joystick_cal_init(void)
{
	defaults();
	load();
}

/* ---- CALIBRATE steps over the selected inputs [first, last) ---------------- */

static int step_begin(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_begin(&capture[i], joystick_raw(i),
					k_uptime_get_32());
	}
	return 0;
}

static int step_centre(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		if (!capture[i].active) {
			return -EAGAIN;
		}
	}
	for (uint8_t i = first; i < last; i++) {
		(void)remappr_joy_calib_centre(&capture[i], joystick_raw(i));
	}
	return 0;
}

/* Every selected capture must finish, or none is taken. */
static int step_finish(uint8_t first, uint8_t last)
{
	struct remappr_joy_calib trial[REMAPPR_JOY_INPUTS_MAX];
	struct remappr_joy_cal out[REMAPPR_JOY_INPUTS_MAX];

	memcpy(trial, capture, sizeof(trial));
	for (uint8_t i = first; i < last; i++) {
		if (remappr_joy_calib_finish(&trial[i], &out[i]) != REMAPPR_JOY_CALIB_OK) {
			return -EAGAIN;
		}
	}
	memcpy(capture, trial, sizeof(capture));
	memcpy(&cal[first], &out[first], (last - first) * sizeof(cal[0]));
	joystick_config_touch();
	LOG_INF("Calibrated inputs %u..%u", first, last - 1U);
	return store();
}

static int step_cancel(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_cancel(&capture[i]);
	}
	return 0;
}

static int step_reset(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_cancel(&capture[i]);
		cal[i] = joystick_default_cal(i);
	}
	joystick_config_touch();
	return store();
}

static int (*const steps[])(uint8_t first, uint8_t last) = {
	[REMAPPR_JOY_CAL_BEGIN] = step_begin,
	[REMAPPR_JOY_CAL_CENTRE] = step_centre,
	[REMAPPR_JOY_CAL_FINISH] = step_finish,
	[REMAPPR_JOY_CAL_CANCEL] = step_cancel,
	[REMAPPR_JOY_CAL_RESET] = step_reset,
};

void joystick_cal_suggest(struct remappr_control_joy_suggest *out)
{
	out->count = joystick_input_count();
	for (uint8_t i = 0; i < out->count && i < REMAPPR_JOY_INPUTS_MAX; i++) {
		struct remappr_joy_suggest s = {
			REMAPPR_JOY_SUGGEST_NONE, REMAPPR_JOY_SUGGEST_NONE,
		};

		/* Finished: centred and no longer capturing. */
		if (capture[i].centred && !capture[i].active) {
			remappr_joy_calib_suggest(&capture[i], &cal[i], &s);
		}
		out->inner_pct[i] = s.inner_pct;
		out->outer_pct[i] = s.outer_pct;
	}
}

int joystick_cal_step(uint8_t axis, uint8_t step)
{
	uint8_t n = joystick_input_count();
	bool all = axis == REMAPPR_JOY_CAL_ALL_AXES;

	if (step >= ARRAY_SIZE(steps) || n == 0U || (!all && axis >= n)) {
		return -EINVAL;
	}
	return steps[step](all ? 0U : axis, all ? n : (uint8_t)(axis + 1U));
}
