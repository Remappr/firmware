/*
 * Remappr joystick — the older calibration interface over the AXES part
 * (input-layout plan §4; docs/protocols/part-wire-v1.md §4).
 *
 * The calibration is the AXES part's AXIS_CALIBRATION procedure now, its
 * result stored per channel by the part subsystem. Kept for one release:
 *
 *   - the JOYSTICK CALIBRATE verb, as steps of that procedure (BEGIN, CENTRE
 *     and FINISH are its BEGIN and two NEXTs), and the deadzones a finished
 *     calibration suggests, for the FINISH reply;
 *   - the record this image stored itself (remappr/joy/cal), moved to the
 *     part once and then deleted.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — CALIBRATE step ids index a const table of the part procedure's steps

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/part_registry.h>

#include "joystick_app.h"

LOG_MODULE_DECLARE(remappr_joystick_cfg);

#define PROC REMAPPR_SENSOR_PROC_AXIS_CALIBRATION

/* The CALIBRATE steps as the procedure's. */
static const uint8_t part_steps[] = {
	[REMAPPR_JOY_CAL_BEGIN] = REMAPPR_PART_STEP_BEGIN,
	[REMAPPR_JOY_CAL_CENTRE] = REMAPPR_PART_STEP_NEXT,
	[REMAPPR_JOY_CAL_FINISH] = REMAPPR_PART_STEP_NEXT,
	[REMAPPR_JOY_CAL_CANCEL] = REMAPPR_PART_STEP_CANCEL,
	[REMAPPR_JOY_CAL_RESET] = REMAPPR_PART_STEP_RESET,
	[REMAPPR_JOY_CAL_UNDO] = REMAPPR_PART_STEP_UNDO,
};

/* One step on @p ch (or every channel) of the part input @p input is on. */
static int run_on(uint8_t input, bool every, uint8_t step)
{
	struct remappr_part_status st;
	uint8_t part = 0U;
	uint8_t ch = 0U;

	if (remappr_axes_locate(input, &part, &ch) != 0) {
		return -EINVAL;
	}
	return remappr_part_run(part, every ? REMAPPR_PART_CH_ALL : ch, PROC, step, &st);
}

/* Every input: once per AXES part, on all its channels. */
static int run_every(uint8_t step)
{
	int last_part = -1;

	for (uint8_t i = 0; i < joystick_input_count(); i++) {
		uint8_t part = 0U;
		uint8_t ch = 0U;

		if (remappr_axes_locate(i, &part, &ch) != 0 || part == last_part) {
			continue;
		}
		last_part = part;

		const int err = run_on(i, true, step);

		if (err != 0) {
			return err;
		}
	}
	return 0;
}

int joystick_cal_step(uint8_t axis, uint8_t step)
{
	const uint8_t n = joystick_input_count();
	const bool all = axis == REMAPPR_JOY_CAL_ALL_AXES;

	if (step >= ARRAY_SIZE(part_steps) || n == 0U || (!all && axis >= n)) {
		return -EINVAL;
	}
	return all ? run_every(part_steps[step]) : run_on(axis, false, part_steps[step]);
}

/* What input @p input's finished calibration suggests, into @p s. */
static void suggest_one(uint8_t input, struct remappr_joy_suggest *s)
{
	struct remappr_part_suggestion sg[REMAPPR_PART_SUGGEST_MAX];
	uint8_t part = 0U;
	uint8_t ch = 0U;

	if (remappr_axes_locate(input, &part, &ch) != 0) {
		return;
	}

	const int n = remappr_part_suggest(part, ch, PROC, sg, ARRAY_SIZE(sg));

	for (int k = 0; k < n; k++) {
		if (sg[k].id == REMAPPR_SENSOR_DEADZONE_INNER) {
			s->inner_pct = (uint8_t)sg[k].value;
		} else if (sg[k].id == REMAPPR_SENSOR_DEADZONE_OUTER) {
			s->outer_pct = (uint8_t)sg[k].value;
		}
	}
}

void joystick_cal_suggest(struct remappr_control_joy_suggest *out)
{
	out->count = joystick_input_count();
	for (uint8_t i = 0; i < out->count && i < REMAPPR_JOY_INPUTS_MAX; i++) {
		struct remappr_joy_suggest s = {
			REMAPPR_JOY_SUGGEST_NONE, REMAPPR_JOY_SUGGEST_NONE,
		};

		suggest_one(i, &s);
		out->inner_pct[i] = s.inner_pct;
		out->outer_pct[i] = s.outer_pct;
	}
}

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define OLD_SUBTREE        "remappr/joy"
#define OLD_KEY            OLD_SUBTREE "/cal"
#define CAL_RECORD_VERSION 1U

/* The record this image stored: one calibration per input, noise filter
 * included. */
struct cal_record {
	uint8_t count;
	uint8_t version;
	struct remappr_joy_cal cal[REMAPPR_JOY_INPUTS_MAX];
};

/* The record before the noise filter (version byte 0): ranges only. */
struct cal_record_v0 {
	uint8_t count;
	uint8_t reserved;
	struct {
		int16_t min;
		int16_t centre;
		int16_t max;
	} cal[REMAPPR_JOY_INPUTS_MAX];
};

static struct remappr_joy_cal found[REMAPPR_JOY_INPUTS_MAX];
static uint8_t found_count;

static void load_v1(settings_read_cb read_cb, void *cb_arg)
{
	struct cal_record r;

	if (read_cb(cb_arg, &r, sizeof(r)) == (ssize_t)sizeof(r) &&
	    r.version == CAL_RECORD_VERSION) {
		memcpy(found, r.cal, sizeof(found));
		found_count = r.count;
	}
}

static void load_v0(settings_read_cb read_cb, void *cb_arg)
{
	struct cal_record_v0 r;

	if (read_cb(cb_arg, &r, sizeof(r)) != (ssize_t)sizeof(r)) {
		return;
	}
	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		found[i] = (struct remappr_joy_cal){
			.min = r.cal[i].min, .centre = r.cal[i].centre, .max = r.cal[i].max,
		};
	}
	found_count = r.count;
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		   void *param)
{
	ARG_UNUSED(param);
	if (strcmp(key, "cal") != 0) {
		return 0;
	}
	if (len == sizeof(struct cal_record)) {
		load_v1(read_cb, cb_arg);
	} else if (len == sizeof(struct cal_record_v0)) {
		load_v0(read_cb, cb_arg);
	}
	return 0;
}

/* Input @p input's old calibration to the part, unless it has its own already
 * or the old one is the board default. */
static void move_one(uint8_t input)
{
	const struct remappr_joy_cal *now = remappr_axes_cal(input);
	uint8_t part = 0U;
	uint8_t ch = 0U;

	if (remappr_axes_calibrated(input) || !remappr_joy_cal_ok(&found[input]) ||
	    memcmp(now, &found[input], sizeof(*now)) == 0 ||
	    remappr_axes_locate(input, &part, &ch) != 0) {
		return;
	}
	remappr_axes_take_cal(input, &found[input]);
	remappr_part_result_save(part, ch, REMAPPR_SENSOR_PROC_AXIS_CALIBRATION);
}

/* Every input has its own calibration: an old record would move nothing. */
static bool all_calibrated(void)
{
	const uint8_t n = joystick_input_count();

	for (uint8_t i = 0; i < n; i++) {
		if (!remappr_axes_calibrated(i)) {
			return false;
		}
	}
	return n > 0U;
}

void joystick_cal_migrate(void)
{
	found_count = 0U;
	/* Once every input is calibrated (the move done, or a calibration since),
	 * the start skips the walk over the settings store for the old key. */
	if (all_calibrated()) {
		return;
	}
	if (settings_load_subtree_direct(OLD_SUBTREE, load_cb, NULL) != 0 ||
	    found_count == 0U) {
		return;
	}
	if (found_count == joystick_input_count()) {
		for (uint8_t i = 0; i < found_count; i++) {
			move_one(i);
		}
	}
	(void)settings_delete(OLD_KEY);
	LOG_INF("Calibration moved to the axes part");
}

#else /* !CONFIG_SETTINGS */

void joystick_cal_migrate(void)
{
}

#endif /* CONFIG_SETTINGS */
