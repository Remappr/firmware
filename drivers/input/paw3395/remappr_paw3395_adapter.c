// Pattern check: Adapter (Tier 1) — applied — maps the generic sensor registry ids onto the PAW3395 driver's own calls (<remappr/paw3395.h>); the per-id accessors are a Dispatch Map (Tier 0).
/*
 * PixArt PAW3395 — sensor adapter (docs/plans/sensor-settings-plan.md §2, §6). What
 * this sensor can do, as the generic registry states it: the settings (by
 * registry id, with their datasheet ranges), the lift cut-off calibration as a
 * two-phase procedure, and live readings. Each id maps onto the driver calls
 * that already exist; the driver itself does not change.
 *
 * Lift calibration: phase 1 is §7.5.1 (move over the surface; NEXT stops it),
 * phase 2 the §7.5.1.1 firmware-aided pass that ends itself after 3000 moving
 * bursts. A result passes when both did; the subsystem stores it per unit and
 * LIFT_CUTOFF's "calibrated" option is valid from then.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT pixart_paw3395

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <remappr/paw3395.h>
#include <remappr/off_wake_room.h>
#include <remappr/part_registry.h>

/* ---- what the sensor can do --------------------------------------------------------- */

#define REST(_id, _min, _max, _step, _name)                                                       \
	{.id = (_id), .type = REMAPPR_PART_TYPE_INT, .flags = REMAPPR_PART_FLAG_ADVANCED,           \
	 .unit = REMAPPR_PART_UNIT_MS, .min = (_min), .max = (_max), .step = (_step),               \
	 .name = (_name)}

static const struct remappr_part_setting paw_settings[] = {
	{.id = REMAPPR_SENSOR_RESOLUTION, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_PERSONALITY, .unit = REMAPPR_PART_UNIT_CPI,
	 .min = 50, .max = 26000, .step = 50, .name = "Resolution"},
	{.id = REMAPPR_SENSOR_READ_PERIOD, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_PERSONALITY, .unit = REMAPPR_PART_UNIT_US,
	 .min = 125, .max = 1000000, .step = 1, .name = "Read period"},
	{.id = REMAPPR_SENSOR_LIFT_CUTOFF, .type = REMAPPR_PART_TYPE_ENUM,
	 .flags = REMAPPR_PART_FLAG_NEEDS_PROCEDURE, .option_count = 3,
	 .options = {REMAPPR_SENSOR_LIFT_1MM, REMAPPR_SENSOR_LIFT_2MM,
		     REMAPPR_SENSOR_LIFT_CALIBRATED},
	 .gated_mask = 1U << 2, .procedure = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION,
	 .name = "Lift cut-off"},
	{.id = REMAPPR_SENSOR_ANGLE_SNAP, .type = REMAPPR_PART_TYPE_BOOL, .name = "Angle snap"},
	{.id = REMAPPR_SENSOR_ANGLE_TUNE, .type = REMAPPR_PART_TYPE_INT,
	 .unit = REMAPPR_PART_UNIT_DEG, .min = -REMAPPR_PAW3395_ANGLE_TUNE_MAX,
	 .max = REMAPPR_PAW3395_ANGLE_TUNE_MAX, .step = 1, .name = "Angle tune"},
	{.id = REMAPPR_SENSOR_PERFORMANCE_MODE, .type = REMAPPR_PART_TYPE_ENUM,
	 .option_count = 4,
	 .options = {REMAPPR_SENSOR_PERF_HIGH, REMAPPR_SENSOR_PERF_LOW_POWER,
		     REMAPPR_SENSOR_PERF_OFFICE, REMAPPR_SENSOR_PERF_CORDED},
	 .name = "Mode"},
	{.id = REMAPPR_SENSOR_STAY_AWAKE, .type = REMAPPR_PART_TYPE_BOOL, .name = "Stay awake"},
	/* §8.2 0x77..0x7E: a count times a unit (and a power-of-two multiplier
	 * for downshifts); the driver snaps a request to what the registers hold
	 * and the subsystem reads the applied value back. */
	REST(REMAPPR_SENSOR_RUN_DOWNSHIFT_MS, 1, 26112, 1, "Run to rest1"),
	REST(REMAPPR_SENSOR_REST1_PERIOD_MS, 1, 255, 1, "Rest1 period"),
	REST(REMAPPR_SENSOR_REST1_DOWNSHIFT_MS, 1, 16646400, 1, "Rest1 to 2"),
	REST(REMAPPR_SENSOR_REST2_PERIOD_MS, 4, 1020, 4, "Rest2 period"),
	REST(REMAPPR_SENSOR_REST2_DOWNSHIFT_MS, 4, 66585600, 1, "Rest2 to 3"),
	REST(REMAPPR_SENSOR_REST3_PERIOD_MS, 8, 2040, 8, "Rest3 period"),
};
REMAPPR_PART_SETTINGS_FIT(paw_settings);

static const struct remappr_part_procedure paw_procedures[] = {
	{.id = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, .phases = 2,
	 .flags = REMAPPR_PART_PROC_HAS_RESULT, .name = "Lift cal"},
};

static const struct remappr_part_metric paw_metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_SURFACE_QUALITY, .max = REMAPPR_PAW3395_SQUAL_MAX},
	{.id = REMAPPR_SENSOR_METRIC_LIFTED, .max = 1},
	{.id = REMAPPR_SENSOR_METRIC_SHUTTER, .max = 0x0FFF},
	{.id = REMAPPR_SENSOR_METRIC_BRIGHTNESS, .max = 127},
};

/* X and Y motion; MOTION is a level interrupt kept armed in sleep, so motion
 * wakes the device at once. */
static const struct remappr_part_io paw_io[] = {
	{.kind = REMAPPR_PART_IO_REL, .count = 2, .flags = REMAPPR_PART_IO_F_WAKE, .b = 0},
};

static const struct remappr_part_desc paw_desc = {
	.name = "PAW3395",
	.cls = REMAPPR_SENSOR_CLASS_POINTER,
	.model_id = 0x3395,
	.io = paw_io,
	.io_count = ARRAY_SIZE(paw_io),
	.settings = paw_settings,
	.setting_count = ARRAY_SIZE(paw_settings),
	.procedures = paw_procedures,
	.procedure_count = ARRAY_SIZE(paw_procedures),
	.metrics = paw_metrics,
	.metric_count = ARRAY_SIZE(paw_metrics),
};

/* ---- per instance ------------------------------------------------------------------- */

struct paw_sensor {
	struct remappr_paw3395_lift_cal cal;   /* the stored calibration       */
	struct remappr_paw3395_lift_cal found; /* this run's phase-1 result    */
	bool has_cal;
	uint32_t period_us;                    /* 0 = the driver's boot period */
	struct remappr_part_status st;       /* the calibration's progress   */
};

#define PAW_DEV(n) DEVICE_DT_INST_GET(n),
static const struct device *const paw_devs[] = {DT_INST_FOREACH_STATUS_OKAY(PAW_DEV)};
static struct paw_sensor paw_state[ARRAY_SIZE(paw_devs)];

static struct paw_sensor *state_of(const struct device *dev)
{
	for (size_t i = 0; i < ARRAY_SIZE(paw_devs); i++) {
		if (paw_devs[i] == dev) {
			return &paw_state[i];
		}
	}
	return NULL;
}

/* ---- settings: one accessor pair per id ---------------------------------------------- */

struct paw_field;
typedef int (*paw_get_fn)(const struct device *dev, const struct paw_field *f, int32_t *v);
typedef int (*paw_set_fn)(const struct device *dev, const struct paw_field *f, int32_t v);

struct paw_field {
	uint8_t id;
	paw_get_fn get;
	paw_set_fn set;
	size_t rest_off; /* rest timings: the field in struct remappr_paw3395_rest */
};

/* The lift option codes, by enum remappr_paw3395_lift. */
static const uint8_t lift_codes[REMAPPR_PAW3395_LIFT_COUNT] = {
	[REMAPPR_PAW3395_LIFT_1MM] = REMAPPR_SENSOR_LIFT_1MM,
	[REMAPPR_PAW3395_LIFT_2MM] = REMAPPR_SENSOR_LIFT_2MM,
	[REMAPPR_PAW3395_LIFT_CALIBRATED] = REMAPPR_SENSOR_LIFT_CALIBRATED,
};

/* The settings the driver holds in RAM (answered before the sensor is up). */
#define CFG_GETTER(_name, _expr)                                                                   \
	static int _name(const struct device *dev, const struct paw_field *f, int32_t *v)          \
	{                                                                                          \
		struct remappr_paw3395_cfg c;                                                      \
		const int err = remappr_paw3395_get_config(dev, &c);                               \
                                                                                                   \
		ARG_UNUSED(f);                                                                     \
		if (err == 0) {                                                                    \
			*v = (int32_t)(_expr);                                                     \
		}                                                                                  \
		return err;                                                                        \
	}

CFG_GETTER(get_resolution, c.cpi_x)
CFG_GETTER(get_lift, lift_codes[c.lift % REMAPPR_PAW3395_LIFT_COUNT])
CFG_GETTER(get_snap, c.angle_snap)
CFG_GETTER(get_tune, c.angle_tune)
CFG_GETTER(get_mode, c.mode)
CFG_GETTER(get_awake, c.force_awake)

static int set_resolution(const struct device *dev, const struct paw_field *f, int32_t v)
{
	ARG_UNUSED(f);
	return remappr_paw3395_set_cpi(dev, (uint32_t)v);
}

static int get_period(const struct device *dev, const struct paw_field *f, int32_t *v)
{
	const struct paw_sensor *s = state_of(dev);

	ARG_UNUSED(f);
	*v = (int32_t)((s->period_us != 0U) ? s->period_us : CONFIG_REMAPPR_PAW3395_INPUT_PERIOD_US);
	return 0;
}

static int set_period(const struct device *dev, const struct paw_field *f, int32_t v)
{
	const int err = remappr_paw3395_set_period_us(dev, (uint32_t)v);

	ARG_UNUSED(f);
	if (err == 0) {
		state_of(dev)->period_us = (uint32_t)v;
	}
	return err;
}

static int set_lift(const struct device *dev, const struct paw_field *f, int32_t v)
{
	const struct paw_sensor *s = state_of(dev);

	ARG_UNUSED(f);
	for (uint8_t lift = 0; lift < REMAPPR_PAW3395_LIFT_COUNT; lift++) {
		if (lift_codes[lift] != v) {
			continue;
		}
		if (lift == REMAPPR_PAW3395_LIFT_CALIBRATED && !s->has_cal) {
			return -EPERM;
		}
		return remappr_paw3395_set_lift(dev, lift, &s->cal);
	}
	return -EINVAL;
}

static int set_snap(const struct device *dev, const struct paw_field *f, int32_t v)
{
	ARG_UNUSED(f);
	return remappr_paw3395_set_angle_snap(dev, v != 0);
}

static int set_tune(const struct device *dev, const struct paw_field *f, int32_t v)
{
	ARG_UNUSED(f);
	return remappr_paw3395_set_angle_tune(dev, (int8_t)v);
}

static int set_mode(const struct device *dev, const struct paw_field *f, int32_t v)
{
	ARG_UNUSED(f);
	return remappr_paw3395_set_mode(dev, (enum remappr_paw3395_mode)v);
}

static int set_awake(const struct device *dev, const struct paw_field *f, int32_t v)
{
	ARG_UNUSED(f);
	return remappr_paw3395_set_awake(dev, v != 0);
}

static int rest_get(const struct device *dev, const struct paw_field *f, int32_t *v)
{
	struct remappr_paw3395_rest r;
	uint32_t ms = 0;
	const int err = remappr_paw3395_get_rest(dev, &r);

	if (err == 0) {
		memcpy(&ms, (const uint8_t *)&r + f->rest_off, sizeof(ms));
		*v = (int32_t)ms;
	}
	return err;
}

/* One timing; the others stay as they are (0 = as left). */
static int rest_set(const struct device *dev, const struct paw_field *f, int32_t v)
{
	struct remappr_paw3395_rest r = {0};
	const uint32_t ms = (uint32_t)v;

	memcpy((uint8_t *)&r + f->rest_off, &ms, sizeof(ms));
	return remappr_paw3395_set_rest(dev, &r);
}

#define REST_FIELD(_id, _member)                                                                  \
	{(_id), rest_get, rest_set, offsetof(struct remappr_paw3395_rest, _member)}

static const struct paw_field paw_fields[] = {
	{REMAPPR_SENSOR_RESOLUTION, get_resolution, set_resolution, 0},
	{REMAPPR_SENSOR_READ_PERIOD, get_period, set_period, 0},
	{REMAPPR_SENSOR_LIFT_CUTOFF, get_lift, set_lift, 0},
	{REMAPPR_SENSOR_ANGLE_SNAP, get_snap, set_snap, 0},
	{REMAPPR_SENSOR_ANGLE_TUNE, get_tune, set_tune, 0},
	{REMAPPR_SENSOR_PERFORMANCE_MODE, get_mode, set_mode, 0},
	{REMAPPR_SENSOR_STAY_AWAKE, get_awake, set_awake, 0},
	REST_FIELD(REMAPPR_SENSOR_RUN_DOWNSHIFT_MS, run_downshift_ms),
	REST_FIELD(REMAPPR_SENSOR_REST1_PERIOD_MS, rest1_period_ms),
	REST_FIELD(REMAPPR_SENSOR_REST1_DOWNSHIFT_MS, rest1_downshift_ms),
	REST_FIELD(REMAPPR_SENSOR_REST2_PERIOD_MS, rest2_period_ms),
	REST_FIELD(REMAPPR_SENSOR_REST2_DOWNSHIFT_MS, rest2_downshift_ms),
	REST_FIELD(REMAPPR_SENSOR_REST3_PERIOD_MS, rest3_period_ms),
};

static const struct paw_field *field_of(uint8_t id)
{
	for (size_t i = 0; i < ARRAY_SIZE(paw_fields); i++) {
		if (paw_fields[i].id == id) {
			return &paw_fields[i];
		}
	}
	return NULL;
}

static bool paw_ready(const struct device *dev)
{
	return remappr_paw3395_is_running(dev);
}

static int paw_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	ARG_UNUSED(ch);
	const struct paw_field *f = field_of(id);

	return (f == NULL) ? -EINVAL : f->get(dev, f, value);
}

static int paw_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value, int32_t *applied)
{
	ARG_UNUSED(ch);
	const struct paw_field *f = field_of(id);
	const int err = (f == NULL) ? -EINVAL : f->set(dev, f, value);

	if (err != 0) {
		return err;
	}
	/* Before the sensor is up a register-backed value (a rest timing) cannot
	 * be read back: the driver holds the request and applies it at power-up,
	 * so what was asked is what applies. */
	if (f->get(dev, f, applied) != 0) {
		*applied = value;
	}
	return 0;
}

/* ---- lift calibration ---------------------------------------------------------------- */

static void cal_state(struct paw_sensor *s, uint8_t state, uint8_t phase, uint8_t result)
{
	s->st = (struct remappr_part_status){.state = state, .phase = phase, .result = result};
}

/* The run passed: keep its result, and re-apply it if the lift already
 * follows a calibration. */
static void cal_done(const struct device *dev, struct paw_sensor *s,
		     const struct remappr_paw3395_lift_cal *cal)
{
	struct remappr_paw3395_cfg c;

	s->cal = *cal;
	s->has_cal = true;
	cal_state(s, REMAPPR_PART_STATE_DONE, 0U, REMAPPR_PART_RESULT_OK);
	if (remappr_paw3395_get_config(dev, &c) == 0 &&
	    c.lift == REMAPPR_PAW3395_LIFT_CALIBRATED) {
		(void)remappr_paw3395_set_lift(dev, REMAPPR_PAW3395_LIFT_CALIBRATED, &s->cal);
	}
}

/* Phase 1 ends: a pass starts the aided phase 2; a fail ends the run. */
static int cal_next(const struct device *dev, struct paw_sensor *s)
{
	if (s->st.state != REMAPPR_PART_STATE_RUNNING) {
		return -EALREADY;
	}
	if (s->st.phase == 2U) {
		cal_done(dev, s, &s->found); /* end early on the phase-1 result */
		return 0;
	}

	const int err = remappr_paw3395_lift_cal_stop(dev, &s->found);

	if (err == -EAGAIN) {
		cal_state(s, REMAPPR_PART_STATE_FAILED, 0U, REMAPPR_PART_RESULT_FAILED);
		return 0;
	}
	if (err != 0) {
		return err;
	}
	if (remappr_paw3395_lift_cal_aid(dev, &s->found) != 0) {
		cal_done(dev, s, &s->found); /* the aided pass is optional */
		return 0;
	}
	cal_state(s, REMAPPR_PART_STATE_RUNNING, 2U, REMAPPR_PART_RESULT_OK);
	return 0;
}

static int cal_begin(const struct device *dev, struct paw_sensor *s)
{
	if (s->st.state == REMAPPR_PART_STATE_RUNNING) {
		return -EALREADY;
	}

	const int err = remappr_paw3395_lift_cal_start(dev);

	if (err == 0) {
		cal_state(s, REMAPPR_PART_STATE_RUNNING, 1U, REMAPPR_PART_RESULT_OK);
	}
	return err;
}

static int cal_cancel(const struct device *dev, struct paw_sensor *s)
{
	struct remappr_paw3395_lift_cal discard;

	if (s->st.state == REMAPPR_PART_STATE_RUNNING && s->st.phase == 1U) {
		(void)remappr_paw3395_lift_cal_stop(dev, &discard); /* leave bank 4 */
	}
	cal_state(s, REMAPPR_PART_STATE_IDLE, 0U, REMAPPR_PART_RESULT_OK);
	return 0;
}

static int cal_reset(const struct device *dev, struct paw_sensor *s)
{
	s->has_cal = false;
	return cal_cancel(dev, s);
}

typedef int (*cal_step_fn)(const struct device *dev, struct paw_sensor *s);

static const cal_step_fn cal_steps[] = {
	[REMAPPR_PART_STEP_BEGIN] = cal_begin,
	[REMAPPR_PART_STEP_NEXT] = cal_next,
	[REMAPPR_PART_STEP_CANCEL] = cal_cancel,
	[REMAPPR_PART_STEP_RESET] = cal_reset,
};

static int paw_status(const struct device *dev, uint8_t ch, uint8_t proc, struct remappr_part_status *st)
{
	ARG_UNUSED(ch);
	struct paw_sensor *s = state_of(dev);
	struct remappr_paw3395_lift_cal cal;
	uint32_t n = 0;

	if (proc != REMAPPR_SENSOR_PROC_LIFT_CALIBRATION) {
		return -EINVAL;
	}
	if (s->st.state == REMAPPR_PART_STATE_RUNNING && s->st.phase == 2U) {
		const int err = remappr_paw3395_lift_cal_aid_result(dev, &cal, &n);

		if (err == 0 || err == -ENODATA) {
			cal_done(dev, s, (err == 0) ? &cal : &s->found);
		} else {
			s->st.progress = (uint16_t)MIN(n, (uint32_t)UINT16_MAX);
			s->st.total = REMAPPR_PAW3395_AID_SAMPLES;
		}
	}
	*st = s->st;
	return 0;
}

static int paw_run(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t step,
		   struct remappr_part_status *st)
{
	ARG_UNUSED(ch);
	if (proc != REMAPPR_SENSOR_PROC_LIFT_CALIBRATION || step >= ARRAY_SIZE(cal_steps)) {
		return -EINVAL;
	}

	const int err = cal_steps[step](dev, state_of(dev));

	return (err != 0) ? err : paw_status(dev, 0U, proc, st);
}

static int paw_read_metrics(const struct device *dev, uint8_t ch, int32_t *values)
{
	ARG_UNUSED(ch);
	struct remappr_paw3395_motion m;
	const int err = remappr_paw3395_sample(dev, &m);

	if (err != 0) {
		return err;
	}
	values[0] = m.squal;
	values[1] = m.lifted;
	values[2] = m.shutter;
	values[3] = remappr_paw3395_avg_rawdata(m.rawdata_sum);
	return 0;
}

static int paw_export(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t *buf, size_t cap)
{
	ARG_UNUSED(ch);
	const struct paw_sensor *s = state_of(dev);

	if (proc != REMAPPR_SENSOR_PROC_LIFT_CALIBRATION || !s->has_cal) {
		return -ENOENT;
	}
	if (cap < 3U) {
		return -ENOSPC;
	}
	buf[0] = s->cal.a;
	buf[1] = s->cal.b;
	buf[2] = s->cal.c;
	return 3;
}

static int paw_import(const struct device *dev, uint8_t ch, uint8_t proc, const uint8_t *buf, size_t len)
{
	ARG_UNUSED(ch);
	struct paw_sensor *s = state_of(dev);

	if (proc != REMAPPR_SENSOR_PROC_LIFT_CALIBRATION) {
		return -EINVAL;
	}
	s->has_cal = (buf != NULL && len == 3U);
	if (s->has_cal) {
		s->cal = (struct remappr_paw3395_lift_cal){.a = buf[0], .b = buf[1], .c = buf[2]};
	}
	return (len == 0U || s->has_cal) ? 0 : -EINVAL;
}

static bool paw_has_result(const struct device *dev, uint8_t ch, uint8_t proc)
{
	ARG_UNUSED(ch);
	return proc == REMAPPR_SENSOR_PROC_LIFT_CALIBRATION && state_of(dev)->has_cal;
}

/* Sleep and off: rest modes on (the chip's own low power), MOTION armed to
 * wake us; for power off, MOTION is the wake pin (paw_off_wake). */
static int paw_power(const struct device *dev, enum remappr_power_level level)
{
	return remappr_paw3395_set_rest_hold(dev, level >= REMAPPR_POWER_SLEEP);
}

/* Power off: MOTION wakes the device, armed by the chip's wake backend. */
static int paw_off_wake(const struct device *dev, struct remappr_part_off_wake *w)
{
	*w = (struct remappr_part_off_wake){.wake = remappr_paw3395_motion_pin(dev),
					     .wake_count = 1U};
	return 0;
}

static int paw_prepare_off(const struct device *dev)
{
	return remappr_paw3395_prepare_off(dev);
}

static void paw_cancel_off(const struct device *dev)
{
	remappr_paw3395_cancel_off(dev);
}

static const struct remappr_part_api paw_api = {
	.ready = paw_ready,
	.get = paw_get,
	.set = paw_set,
	.run = paw_run,
	.status = paw_status,
	.metrics = paw_read_metrics,
	.result_export = paw_export,
	.result_import = paw_import,
	.has_result = paw_has_result,
	.power = paw_power,
	.off_wake = paw_off_wake,
	.prepare_off = paw_prepare_off,
	.cancel_off = paw_cancel_off,
};

/* ---- one registry entry per sensor on the board ---------------------------------------- */

#define PAW_SENSOR(n)                                                                              \
	REMAPPR_PART_DT_INST_DEFAULTS_DEFINE(n)                                                    \
	REMAPPR_PART_DEFINE(paw3395_part_##n, .desc = &paw_desc, .dev = DEVICE_DT_INST_GET(n),     \
			    .api = &paw_api, REMAPPR_PART_DT_INST_DEFAULTS(n));                    \
	REMAPPR_OFF_WAKE_ROOM(paw3395_part_##n, 1, 1); /* MOTION wakes it */

DT_INST_FOREACH_STATUS_OKAY(PAW_SENSOR)
