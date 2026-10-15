/*
 * Remappr joystick — the unit's calibration (input-layout plan §4, CALIBRATE).
 *
 * Each analog input is read against {raw min, centre, max} through a noise
 * filter. The board's default is the driver's output range with the centre
 * halfway and no filter; a capture (begin, sweep, rests, centre, finish)
 * replaces it. Calibration belongs to the stick, not to a config: it is
 * stored under its own settings key, so a COMMIT never resets it, and RESET
 * goes back to the board default. FINISH, RESET and UNDO keep the calibration
 * they replace, so UNDO can go back to it (and UNDO again forward) until the
 * unit restarts.
 *
 * While both inputs of a stick (2n, 2n + 1) capture, their readings also
 * trace its rim, which suggests a radial stick's outer deadzone.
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

#define PAIRS_MAX (REMAPPR_JOY_INPUTS_MAX / 2U)

static struct remappr_joy_cal cal[REMAPPR_JOY_INPUTS_MAX];
/* What FINISH, RESET or UNDO last replaced, per input (bit i of prev_set). */
static struct remappr_joy_cal prev[REMAPPR_JOY_INPUTS_MAX];
static uint8_t prev_set;
static struct remappr_joy_calib capture[REMAPPR_JOY_INPUTS_MAX];
static struct remappr_joy_rim rim[PAIRS_MAX];

const struct remappr_joy_cal *joystick_cal(uint8_t input)
{
	return &cal[input < REMAPPR_JOY_INPUTS_MAX ? input : 0];
}

uint8_t joystick_cal_flags(uint8_t input)
{
	return (input < REMAPPR_JOY_INPUTS_MAX && (prev_set & BIT(input)))
		       ? REMAPPR_JOY_CAL_FLAG_UNDO
		       : 0U;
}

/* Both inputs of stick @p pair are capturing. */
static bool pair_capturing(uint8_t pair)
{
	uint8_t x = (uint8_t)(2U * pair);

	return x + 1U < joystick_input_count() && capture[x].active &&
	       capture[x + 1U].active;
}

/* The stick @p input belongs to, while it captures, traces its rim. */
static void rim_track(uint8_t input)
{
	uint8_t pair = input / 2U;
	uint8_t x = (uint8_t)(2U * pair);
	int16_t raws[2] = {joystick_raw(x), joystick_raw(x + 1U)};
	const struct remappr_joy_cal *ref[2] = {&cal[x], &cal[x + 1U]};

	if (pair >= PAIRS_MAX || !pair_capturing(pair)) {
		return;
	}
	remappr_joy_rim_sample(&rim[pair], raws, ref);
}

void joystick_cal_sample(uint8_t input, int16_t raw)
{
	if (input >= REMAPPR_JOY_INPUTS_MAX) {
		return;
	}
	remappr_joy_calib_sample(&capture[input], raw, k_uptime_get_32());
	rim_track(input);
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
#define CAL_RECORD_VERSION 1U

/* The stored record: one calibration per input, noise filter included. */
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

/* Stored calibrations fit this board: its input count and every range sane. */
static bool record_ok(uint8_t count, const struct remappr_joy_cal *c)
{
	if (count != joystick_input_count()) {
		return false;
	}
	for (uint8_t i = 0; i < count; i++) {
		if (!remappr_joy_cal_ok(&c[i])) {
			return false;
		}
	}
	return true;
}

static void take_record(uint8_t count, const struct remappr_joy_cal *c)
{
	if (record_ok(count, c)) {
		memcpy(cal, c, count * sizeof(cal[0]));
	}
}

static void load_v1(settings_read_cb read_cb, void *cb_arg)
{
	struct cal_record r;

	if (read_cb(cb_arg, &r, sizeof(r)) == (ssize_t)sizeof(r) &&
	    r.version == CAL_RECORD_VERSION) {
		take_record(r.count, r.cal);
	}
}

static void load_v0(settings_read_cb read_cb, void *cb_arg)
{
	struct cal_record_v0 r;
	struct remappr_joy_cal c[REMAPPR_JOY_INPUTS_MAX] = {0};

	if (read_cb(cb_arg, &r, sizeof(r)) != (ssize_t)sizeof(r)) {
		return;
	}
	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		c[i].min = r.cal[i].min;
		c[i].centre = r.cal[i].centre;
		c[i].max = r.cal[i].max;
	}
	take_record(r.count, c);
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb,
		   void *cb_arg, void *param)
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
	struct cal_record r = {
		.count = joystick_input_count(),
		.version = CAL_RECORD_VERSION,
	};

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

/* Keep what [first, last) reads with now, for UNDO. */
static void keep(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		prev[i] = cal[i];
		prev_set |= (uint8_t)BIT(i);
	}
}

/* The calibration changed: re-read every axis and store it. */
static int changed(uint8_t first, uint8_t last, const char *what)
{
	joystick_config_touch();
	LOG_INF("%s inputs %u..%u", what, first, last - 1U);
	return store();
}

static int step_begin(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_begin(&capture[i], joystick_raw(i),
					k_uptime_get_32());
	}
	for (uint8_t p = first / 2U; p < PAIRS_MAX && 2U * p < last; p++) {
		remappr_joy_rim_reset(&rim[p]);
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
	keep(first, last);
	memcpy(&cal[first], &out[first], (last - first) * sizeof(cal[0]));
	return changed(first, last, "Calibrated");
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
	keep(first, last);
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_cancel(&capture[i]);
		cal[i] = joystick_default_cal(i);
	}
	return changed(first, last, "Calibration reset on");
}

/* Swap each selected input's calibration with the one it replaced, so a
 * second UNDO goes forward again. Every input needs one, or none swaps. */
static int step_undo(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		if (!(prev_set & BIT(i))) {
			return -EAGAIN;
		}
	}
	for (uint8_t i = first; i < last; i++) {
		struct remappr_joy_cal was = cal[i];

		remappr_joy_calib_cancel(&capture[i]);
		cal[i] = prev[i];
		prev[i] = was;
	}
	return changed(first, last, "Calibration undone on");
}

static int (*const steps[])(uint8_t first, uint8_t last) = {
	[REMAPPR_JOY_CAL_BEGIN] = step_begin,
	[REMAPPR_JOY_CAL_CENTRE] = step_centre,
	[REMAPPR_JOY_CAL_FINISH] = step_finish,
	[REMAPPR_JOY_CAL_CANCEL] = step_cancel,
	[REMAPPR_JOY_CAL_RESET] = step_reset,
	[REMAPPR_JOY_CAL_UNDO] = step_undo,
};

/* ---- what a finished capture suggests --------------------------------------- */

/* Centred and no longer capturing. */
static bool finished(uint8_t input)
{
	return capture[input].centred && !capture[input].active;
}

/* The deadzones input @p i's capture suggests: its stick's, measured as one,
 * when it is a radial stick and both its inputs finished; else its own. */
static void suggest_one(uint8_t i, struct remappr_joy_suggest *s)
{
	uint8_t x = (uint8_t)(i & ~1U);
	const struct remappr_joy_calib *c[2] = {&capture[x], &capture[x + 1U]};
	const struct remappr_joy_cal *k[2] = {&cal[x], &cal[x + 1U]};

	if (!finished(i)) {
		return;
	}
	if (joystick_radial_pair(i) && finished(x) && finished(x + 1U)) {
		remappr_joy_calib_suggest_stick(c, k, &rim[x / 2U], s);
		return;
	}
	remappr_joy_calib_suggest(&capture[i], &cal[i], s);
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

int joystick_cal_step(uint8_t axis, uint8_t step)
{
	uint8_t n = joystick_input_count();
	bool all = axis == REMAPPR_JOY_CAL_ALL_AXES;

	if (step >= ARRAY_SIZE(steps) || n == 0U || (!all && axis >= n)) {
		return -EINVAL;
	}
	return steps[step](all ? 0U : axis, all ? n : (uint8_t)(axis + 1U));
}
