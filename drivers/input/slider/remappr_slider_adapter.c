// Pattern check: Adapter (Tier 1) — extended — maps the part registry ids onto the slider driver's calls (<remappr/slider_input.h>), as drivers/input/kbd_matrix/remappr_kbd_matrix_adapter.c does for the matrix.
/*
 * Remappr analog slider — part adapter. Each `remappr,slider` node is one
 * SLIDER part: its read period, invert and deadband are part settings, and
 * the AXIS_CALIBRATION procedure takes the travel's two ends and how much the
 * reading wanders at rest:
 *
 *   BEGIN  start the sweep: slide end to end                  (phase 1)
 *          -EAGAIN at NEXT while it has not travelled 1/8 of the scale
 *   NEXT   end it; let go now: measure the rest               (phase 2)
 *   NEXT   take the travel                                    (DONE)
 *          -EAGAIN before REST_MS, or when the rest moved more than the
 *          widest deadband (it starts again)
 *   CANCEL drop the run; RESET back to the full scale;
 *   UNDO   back to the travel the last finish, RESET or UNDO replaced.
 *
 * The rest's jitter, in 0..255 steps of the new travel, plus one is the noise
 * floor: the slider gates with the larger of it and the deadband setting, so a
 * noisy pot's jitter never gets through (the joystick's fuzz, for a slider).
 * A finished run is the part's result (u16 lo | u16 hi | u8 floor,
 * little-endian), kept per unit by the part subsystem, so a worn pot that never
 * reaches its rails still reads 0..255; a 4-byte result from before the rest
 * phase loads with no floor. Asleep the slider stops reading.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_slider

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <remappr/part_registry.h>
#include <remappr/slider_input.h>
#include <remappr/ui_input.h>

#define PROC    REMAPPR_SENSOR_PROC_AXIS_CALIBRATION
#define CAL_LEN    5U /* u16 lo | u16 hi | u8 floor */
#define CAL_LEN_V1 4U /* u16 lo | u16 hi, before the rest phase */
#define REST_MS ((uint32_t)CONFIG_REMAPPR_SLIDER_CAL_REST_MS)
#define DEADBAND_MIN 1
#define DEADBAND_MAX 32

/* ---- what a slider can do ------------------------------------------------------------ */

static const struct remappr_part_setting sl_settings[] = {
	{.id = REMAPPR_SENSOR_SCAN_PERIOD_MS, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_ADVANCED, .unit = REMAPPR_PART_UNIT_MS, .min = 5, .max = 500,
	 .step = 5, .name = "Read period"},
	{.id = REMAPPR_SENSOR_AXIS_INVERT, .type = REMAPPR_PART_TYPE_BOOL, .name = "Invert"},
	{.id = REMAPPR_SENSOR_DEADBAND, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_ADVANCED, .min = DEADBAND_MIN, .max = DEADBAND_MAX, .step = 1, .name = "Deadband"},
};
REMAPPR_PART_SETTINGS_FIT(sl_settings);

static const struct remappr_part_procedure sl_procedures[] = {
	{.id = PROC, .phases = 2, .flags = REMAPPR_PART_PROC_HAS_RESULT, .name = "Calibration"},
};

static const struct remappr_part_metric sl_metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_RAW, .max = UINT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_CAL_MIN, .max = UINT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_CAL_MAX, .max = UINT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_FUZZ, .max = DEADBAND_MAX},
};

/* The position, 0..255. */
static const struct remappr_part_io sl_io[] = {
	{.kind = REMAPPR_PART_IO_ABS, .count = 1, .a = 8},
};

static const struct remappr_part_desc sl_desc = {
	.name = "Slider",
	.cls = REMAPPR_SENSOR_CLASS_SLIDER,
	.io = sl_io,
	.io_count = ARRAY_SIZE(sl_io),
	.settings = sl_settings,
	.setting_count = ARRAY_SIZE(sl_settings),
	.procedures = sl_procedures,
	.procedure_count = ARRAY_SIZE(sl_procedures),
	.metrics = sl_metrics,
	.metric_count = ARRAY_SIZE(sl_metrics),
};

/* ---- per slider: the procedure's state ------------------------------------------------ */

#define SL_DEV(n) DEVICE_DT_INST_GET(n),

static const struct device *const sl_devs[] = {DT_INST_FOREACH_STATUS_OKAY(SL_DEV)};

struct sl_state {
	struct remappr_part_status status;
	uint16_t prev_lo;
	uint16_t prev_hi;
	uint8_t prev_floor;
	uint16_t pend_lo;     /* the sweep's travel, taken at the end of the rest */
	uint16_t pend_hi;
	uint32_t rest_ms;     /* when the rest began                            */
	bool calibrated;      /* the travel is a result, not the full scale */
	bool prev_set;        /* there is a travel to UNDO to                */
	bool prev_calibrated; /* ... and it was a result                     */
};

static struct sl_state sl_states[ARRAY_SIZE(sl_devs)];

static struct sl_state *state_of(const struct device *dev)
{
	for (size_t i = 0; i < ARRAY_SIZE(sl_devs); i++) {
		if (sl_devs[i] == dev) {
			return &sl_states[i];
		}
	}
	return NULL;
}

/* ---- settings ------------------------------------------------------------------------- */

static bool sl_ready(const struct device *dev)
{
	return device_is_ready(dev);
}

static int32_t get_period(const struct device *dev)
{
	return remappr_slider_period(dev);
}

static int32_t get_invert(const struct device *dev)
{
	return remappr_slider_inverted(dev) ? 1 : 0;
}

static int32_t get_deadband(const struct device *dev)
{
	return remappr_slider_deadband(dev);
}

static int put_period(const struct device *dev, int32_t v)
{
	return remappr_slider_set_period(dev, (uint16_t)v);
}

static int put_invert(const struct device *dev, int32_t v)
{
	return remappr_slider_set_invert(dev, v != 0);
}

static int put_deadband(const struct device *dev, int32_t v)
{
	return remappr_slider_set_deadband(dev, (uint8_t)v);
}

/* Setting id -> the driver's read-back and setter (values arrive in range). */
static const struct {
	uint8_t id;
	int32_t (*get)(const struct device *dev);
	int (*put)(const struct device *dev, int32_t v);
} sl_fields[] = {
	{REMAPPR_SENSOR_SCAN_PERIOD_MS, get_period, put_period},
	{REMAPPR_SENSOR_AXIS_INVERT, get_invert, put_invert},
	{REMAPPR_SENSOR_DEADBAND, get_deadband, put_deadband},
};

static int field_of(uint8_t id)
{
	for (size_t i = 0; i < ARRAY_SIZE(sl_fields); i++) {
		if (sl_fields[i].id == id) {
			return (int)i;
		}
	}
	return -EINVAL;
}

static int sl_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	const int f = field_of(id);

	ARG_UNUSED(ch);

	if (f < 0) {
		return f;
	}
	*value = sl_fields[f].get(dev);
	return 0;
}

static int sl_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		  int32_t *applied)
{
	const int f = field_of(id);

	ARG_UNUSED(ch);

	if (f < 0) {
		return f;
	}

	const int err = sl_fields[f].put(dev, value);

	if (err == 0) {
		*applied = value;
	}
	return err;
}

/* ---- the calibration procedure ---------------------------------------------------------- */

static void set_status(struct sl_state *s, uint8_t state, uint8_t phase)
{
	s->status = (struct remappr_part_status){.state = state, .phase = phase};
}

/* Keep the travel and floor read with now, for UNDO. */
static void keep(const struct device *dev, struct sl_state *s)
{
	remappr_slider_range(dev, &s->prev_lo, &s->prev_hi);
	s->prev_floor = remappr_slider_floor(dev);
	s->prev_calibrated = s->calibrated;
	s->prev_set = true;
}

/* Drop whatever a run was capturing. */
static void drop_run(const struct device *dev)
{
	remappr_slider_sweep_cancel(dev);
	remappr_slider_rest_cancel(dev);
}

static int step_begin(const struct device *dev, struct sl_state *s)
{
	remappr_slider_rest_cancel(dev);
	(void)remappr_slider_sweep_begin(dev);
	set_status(s, REMAPPR_PART_STATE_RUNNING, 1U);
	return 0;
}

/* Phase 1 -> 2: the sweep's ends wait for the rest. */
static int next_sweep(const struct device *dev, struct sl_state *s)
{
	const int err = remappr_slider_sweep_finish(dev, &s->pend_lo, &s->pend_hi);

	if (err != 0) {
		return err;
	}
	(void)remappr_slider_rest_begin(dev);
	s->rest_ms = k_uptime_get_32();
	set_status(s, REMAPPR_PART_STATE_RUNNING, 2U);
	return 0;
}

/* Phase 2 -> DONE: the travel, and the rest's jitter as its noise floor. A
 * rest that moved more than the widest deadband was not a rest: it starts
 * again. */
static int next_rest(const struct device *dev, struct sl_state *s)
{
	uint16_t spread = 0U;

	if (k_uptime_get_32() - s->rest_ms < REST_MS ||
	    remappr_slider_rest_spread(dev, &spread) != 0) {
		return -EAGAIN;
	}

	const uint8_t noise = remappr_ui_slider_noise(spread, s->pend_lo, s->pend_hi);

	if (noise >= DEADBAND_MAX) {
		(void)remappr_slider_rest_begin(dev);
		s->rest_ms = k_uptime_get_32();
		return -EAGAIN;
	}
	remappr_slider_rest_cancel(dev);
	keep(dev, s);
	(void)remappr_slider_set_range(dev, s->pend_lo, s->pend_hi);
	(void)remappr_slider_set_floor(dev, noise + 1U);
	s->calibrated = true;
	set_status(s, REMAPPR_PART_STATE_DONE, 0U);
	return 0;
}

static int step_next(const struct device *dev, struct sl_state *s)
{
	if (s->status.state != REMAPPR_PART_STATE_RUNNING) {
		return -EINVAL;
	}
	return (s->status.phase == 1U) ? next_sweep(dev, s) : next_rest(dev, s);
}

static int step_cancel(const struct device *dev, struct sl_state *s)
{
	drop_run(dev);
	set_status(s, REMAPPR_PART_STATE_IDLE, 0U);
	return 0;
}

static int step_reset(const struct device *dev, struct sl_state *s)
{
	keep(dev, s);
	drop_run(dev);
	(void)remappr_slider_set_range(dev, 0U, remappr_slider_full_scale(dev));
	(void)remappr_slider_set_floor(dev, 0U);
	s->calibrated = false;
	set_status(s, REMAPPR_PART_STATE_IDLE, 0U);
	return 0;
}

/* Swap the travel with the one it replaced, so a second UNDO goes forward. */
static int step_undo(const struct device *dev, struct sl_state *s)
{
	uint16_t lo = 0U;
	uint16_t hi = 0U;

	if (!s->prev_set) {
		return -EAGAIN;
	}

	const bool was_own = s->calibrated;
	const uint8_t floor = remappr_slider_floor(dev);

	remappr_slider_range(dev, &lo, &hi);
	drop_run(dev);
	(void)remappr_slider_set_range(dev, s->prev_lo, s->prev_hi);
	(void)remappr_slider_set_floor(dev, s->prev_floor);
	s->calibrated = s->prev_calibrated;
	s->prev_lo = lo;
	s->prev_hi = hi;
	s->prev_floor = floor;
	s->prev_calibrated = was_own;
	set_status(s, REMAPPR_PART_STATE_IDLE, 0U);
	return 0;
}

static int (*const steps[])(const struct device *dev, struct sl_state *s) = {
	[REMAPPR_PART_STEP_BEGIN] = step_begin,
	[REMAPPR_PART_STEP_NEXT] = step_next,
	[REMAPPR_PART_STEP_CANCEL] = step_cancel,
	[REMAPPR_PART_STEP_RESET] = step_reset,
	[REMAPPR_PART_STEP_UNDO] = step_undo,
};

static int sl_status(const struct device *dev, uint8_t ch, uint8_t proc,
		     struct remappr_part_status *st)
{
	const struct sl_state *s = state_of(dev);

	ARG_UNUSED(ch);

	if (proc != PROC || s == NULL) {
		return -EINVAL;
	}
	*st = s->status;
	return 0;
}

static int sl_run(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t step,
		  struct remappr_part_status *st)
{
	struct sl_state *s = state_of(dev);

	if (proc != PROC || s == NULL || step >= ARRAY_SIZE(steps)) {
		return -EINVAL;
	}

	const int err = steps[step](dev, s);

	return (err != 0) ? err : sl_status(dev, ch, proc, st);
}

static bool sl_has_result(const struct device *dev, uint8_t ch, uint8_t proc)
{
	const struct sl_state *s = state_of(dev);

	ARG_UNUSED(ch);
	return proc == PROC && s != NULL && s->calibrated;
}

static int sl_export(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t *buf,
		     size_t cap)
{
	uint16_t lo = 0U;
	uint16_t hi = 0U;

	if (!sl_has_result(dev, ch, proc)) {
		return -ENOENT;
	}
	if (cap < CAL_LEN) {
		return -ENOSPC;
	}
	remappr_slider_range(dev, &lo, &hi);
	sys_put_le16(lo, &buf[0]);
	sys_put_le16(hi, &buf[2]);
	buf[4] = remappr_slider_floor(dev);
	return CAL_LEN;
}

static int sl_import(const struct device *dev, uint8_t ch, uint8_t proc, const uint8_t *buf,
		     size_t len)
{
	struct sl_state *s = state_of(dev);

	ARG_UNUSED(ch);

	if (proc != PROC || s == NULL) {
		return -EINVAL;
	}
	if (buf == NULL || len == 0U) {
		s->calibrated = false;
		(void)remappr_slider_set_floor(dev, 0U);
		return remappr_slider_set_range(dev, 0U, remappr_slider_full_scale(dev));
	}
	if ((len != CAL_LEN && len != CAL_LEN_V1) || (len == CAL_LEN && buf[4] > DEADBAND_MAX)) {
		return -EINVAL;
	}

	const int err = remappr_slider_set_range(dev, sys_get_le16(&buf[0]), sys_get_le16(&buf[2]));

	if (err != 0) {
		return err;
	}
	(void)remappr_slider_set_floor(dev, (len == CAL_LEN) ? buf[4] : 0U);
	s->calibrated = true;
	return 0;
}

/* ---- readings and power ------------------------------------------------------------------ */

static int sl_readings(const struct device *dev, uint8_t ch, int32_t *values)
{
	uint16_t lo = 0U;
	uint16_t hi = 0U;

	ARG_UNUSED(ch);
	remappr_slider_range(dev, &lo, &hi);
	values[0] = remappr_slider_raw(dev);
	values[1] = lo;
	values[2] = hi;
	values[3] = remappr_slider_floor(dev);
	return 0;
}

/* A slider wakes nothing: asleep or off it stops reading. */
static int sl_power(const struct device *dev, enum remappr_power_level level)
{
	if (level >= REMAPPR_POWER_SLEEP) {
		remappr_slider_pause(dev);
		return 0;
	}
	remappr_slider_resume(dev);
	return 0;
}

static const struct remappr_part_api sl_api = {
	.ready = sl_ready,
	.get = sl_get,
	.set = sl_set,
	.run = sl_run,
	.status = sl_status,
	.metrics = sl_readings,
	.result_export = sl_export,
	.result_import = sl_import,
	.has_result = sl_has_result,
	.power = sl_power,
};

/* ---- one registry entry per slider --------------------------------------------------- */

#define SL_PART(n)                                                                                 \
	REMAPPR_PART_DT_INST_DEFAULTS_DEFINE(n)                                                    \
	REMAPPR_PART_DEFINE(slider_part_##n, .desc = &sl_desc, .dev = DEVICE_DT_INST_GET(n),       \
			    .api = &sl_api, REMAPPR_PART_DT_INST_DEFAULTS(n));

DT_INST_FOREACH_STATUS_OKAY(SL_PART)
