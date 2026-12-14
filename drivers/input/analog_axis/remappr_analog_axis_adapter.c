// Pattern check: Adapter (Tier 1) — extended — another remappr_part_api implementation (like remappr_paw3395_adapter.c), mapping registry ids onto lib/joystick calibration and shaping.
/*
 * Remappr analog axes as an AXES part (<remappr/part_axes.h>,
 * docs/protocols/part-wire-v1.md): every analog-axis node is one part, its children its
 * channels. Per channel: invert, radial, curve and both deadzones (PER_CHANNEL
 * settings), and the AXIS_CALIBRATION procedure:
 *
 *   BEGIN  start capturing: sweep the stick to every edge     (phase 1)
 *   NEXT   the stick rests now: take the centre               (phase 2)
 *   NEXT   end the capture, apply it                          (DONE)
 *   CANCEL drop the capture; RESET back to the board default;
 *   UNDO   back to the calibration the last finish, RESET or UNDO replaced.
 *
 * Run on every channel at once (REMAPPR_PART_CH_ALL), every capture must
 * finish or none is taken. A finished calibration is the channel's result,
 * stored per unit by the part subsystem; a radial stick's captures also trace
 * its rim, which suggests the stick's outer deadzone.
 *
 * The analog-axis driver passes raw counts through; its output range is the
 * board's default calibration.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT analog_axis

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <remappr/part_axes.h>
#include <remappr/part_registry.h>
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif

#define CAL_LEN 8U /* i16 min | i16 centre | i16 max | u16 fuzz */

/* ---- the board's axes ------------------------------------------------------ */

struct axis_def {
	const struct device *dev;
	uint16_t code;
	int16_t min;
	int16_t max;
};

#define AXIS_DEF(child)                                                                            \
	{.dev = DEVICE_DT_GET(DT_PARENT(child)),                                                   \
	 .code = DT_PROP(child, zephyr_axis),                                                      \
	 .min = DT_PROP(child, out_min),                                                           \
	 .max = DT_PROP(child, out_max)},
#define AXES_OF(n) DT_INST_FOREACH_CHILD_STATUS_OKAY(n, AXIS_DEF)

static const struct axis_def axes[] = {DT_INST_FOREACH_STATUS_OKAY(AXES_OF)};
#define AXIS_COUNT ARRAY_SIZE(axes)
BUILD_ASSERT(AXIS_COUNT <= REMAPPR_JOY_INPUTS_MAX,
	     "more analog-axis channels than the joystick report has axes");

/* The state below is sized from the board's channels (invariant 1 of
 * docs/plans/universal-device-model.md), at least one so an empty board still
 * builds. */
#define INPUTS_MAX MAX(AXIS_COUNT, 1U)
#define PAIRS_MAX  MAX(AXIS_COUNT / 2U, 1U)

/* ---- state, by input ------------------------------------------------------- */

static struct remappr_joy_axis_cfg shape[INPUTS_MAX];
static struct remappr_joy_cal cal[INPUTS_MAX];
static struct remappr_joy_cal prev[INPUTS_MAX]; /* what the last change replaced */
static uint8_t prev_set;        /* inputs with a prev to UNDO to         */
static uint8_t calibrated;      /* inputs with a calibration of their own */
static uint8_t prev_calibrated; /* ... and whether prev was one          */
static struct remappr_joy_calib capture[INPUTS_MAX];
static struct remappr_joy_rim rim[PAIRS_MAX];
static struct remappr_part_status status[INPUTS_MAX];
static int16_t raw[INPUTS_MAX];
static int16_t held[INPUTS_MAX]; /* raw through the noise filter */
static uint8_t sampled;          /* inputs the driver has reported   */
static uint32_t generation;
#if defined(CONFIG_REMAPPR_POWER)
static int16_t moved_from[INPUTS_MAX]; /* held where activity last counted */
static uint8_t off_rest;               /* inputs held away from their rest */
#endif

/* held[], cal[] and shape[] are written by the driver's input callback and by
 * procedures and config on other threads, and read by the joystick thread
 * through remappr_axes_value(). Writers update them under this lock; the reader
 * copies what it needs under it, so a sample never mixes two calibrations. */
static struct k_spinlock axes_lock;

/* Until the driver reports an input, it rests at its calibrated centre. */
static void rest_unsampled(uint8_t input)
{
	if (!(sampled & BIT(input))) {
		raw[input] = cal[input].centre;
		K_SPINLOCK(&axes_lock) {
			held[input] = raw[input];
		}
	}
}

uint8_t remappr_axes_count(void)
{
	return (uint8_t)AXIS_COUNT;
}

/* The first input of the part on @p dev, and how many it has. */
static int range_of(const struct device *dev, uint8_t *first, uint8_t *count)
{
	uint8_t n = 0U;

	for (uint8_t i = 0; i < AXIS_COUNT; i++) {
		if (axes[i].dev != dev) {
			continue;
		}
		if (n == 0U) {
			*first = i;
		}
		n++;
	}
	*count = n;
	return (n == 0U) ? -ENOENT : 0;
}

/* Input of channel @p ch of the part on @p dev, or -EINVAL. */
static int input_of(const struct device *dev, uint8_t ch)
{
	uint8_t first = 0U;
	uint8_t count = 0U;

	if (range_of(dev, &first, &count) != 0 || ch >= count) {
		return -EINVAL;
	}
	return first + ch;
}

int remappr_axes_locate(uint8_t input, uint8_t *part, uint8_t *ch)
{
	uint8_t first = 0U;
	uint8_t count = 0U;

	if (input >= AXIS_COUNT) {
		return -ENOENT;
	}

	const int index = remappr_part_index_of(axes[input].dev);

	if (index < 0 || range_of(axes[input].dev, &first, &count) != 0) {
		return -ENOENT;
	}
	*part = (uint8_t)index;
	*ch = (uint8_t)(input - first);
	return 0;
}

static struct remappr_joy_cal board_cal(uint8_t input)
{
	struct remappr_joy_cal c = {.min = axes[input].min, .max = axes[input].max};

	c.centre = (int16_t)(((int32_t)c.min + c.max) / 2);
	return c;
}

static int init_axes(void)
{
	for (uint8_t i = 0; i < AXIS_COUNT; i++) {
		K_SPINLOCK(&axes_lock) {
			remappr_joy_axis_defaults(&shape[i], i);
			cal[i] = board_cal(i);
		}
		rest_unsampled(i);
	}
	return 0;
}

SYS_INIT(init_axes, APPLICATION, 0);

/* ---- what the personality reads ------------------------------------------- */

int16_t remappr_axes_raw(uint8_t input)
{
	return (input < AXIS_COUNT) ? raw[input] : 0;
}

uint32_t remappr_axes_generation(void)
{
	return generation;
}

const struct remappr_joy_cal *remappr_axes_cal(uint8_t input)
{
	return &cal[(input < AXIS_COUNT) ? input : 0];
}

const struct remappr_joy_axis_cfg *remappr_axes_shape(uint8_t input)
{
	return &shape[(input < AXIS_COUNT) ? input : 0];
}

bool remappr_axes_can_undo(uint8_t input)
{
	return input < AXIS_COUNT && (prev_set & BIT(input)) != 0U;
}

bool remappr_axes_calibrated(uint8_t input)
{
	return input < AXIS_COUNT && (calibrated & BIT(input)) != 0U;
}

/* Inputs @p x and @p x + 1 are one stick: the same part, both radial. */
static bool pair_radial(uint8_t x)
{
	return x + 1U < AXIS_COUNT && axes[x].dev == axes[x + 1U].dev &&
	       (shape[x].flags & shape[x + 1U].flags & REMAPPR_JOY_AXIS_FLAG_RADIAL) != 0U;
}

bool remappr_axes_radial(uint8_t input)
{
	return input < AXIS_COUNT && pair_radial((uint8_t)(input & ~1U));
}

uint8_t remappr_axes_values(uint8_t input, int16_t out[2], uint8_t *first)
{
	const uint8_t x = (uint8_t)(input & ~1U);
	const uint8_t n_in = (x + 1U < AXIS_COUNT) ? 2U : 1U;
	int16_t h[2] = {0};
	struct remappr_joy_cal k[2];
	struct remappr_joy_axis_cfg a[2];
	bool radial;

	*first = input;
	if (input >= AXIS_COUNT) {
		out[0] = 0;
		return 1U;
	}
	K_SPINLOCK(&axes_lock) {
		radial = pair_radial(x);
		for (uint8_t i = 0; i < n_in; i++) {
			h[i] = held[x + i];
			k[i] = cal[x + i];
			a[i] = shape[x + i];
		}
	}
	if (!radial) {
		const uint8_t i = input - x;

		out[0] = remappr_joy_axis_value(h[i], &k[i], &a[i]);
		return 1U;
	}

	const int16_t n[2] = {remappr_joy_normalize(h[0], &k[0]),
			      remappr_joy_normalize(h[1], &k[1])};
	const struct remappr_joy_axis_cfg *c[2] = {&a[0], &a[1]};

	remappr_joy_shape_stick(n, c, out);
	*first = x;
	return 2U;
}

int16_t remappr_axes_value(uint8_t input)
{
	int16_t out[2];
	uint8_t first;

	(void)remappr_axes_values(input, out, &first);
	return out[input - first];
}

/* ---- samples and captures --------------------------------------------------- */

/* Both inputs of stick @p pair are capturing. */
static bool pair_capturing(uint8_t pair)
{
	const uint8_t x = (uint8_t)(2U * pair);

	return x + 1U < AXIS_COUNT && capture[x].active && capture[x + 1U].active;
}

/* While both inputs of a stick capture, they trace its rim. */
static void rim_track(uint8_t input)
{
	const uint8_t pair = input / 2U;
	const uint8_t x = (uint8_t)(2U * pair);

	if (pair >= PAIRS_MAX || !pair_capturing(pair)) {
		return;
	}

	int16_t r[2] = {raw[x], raw[x + 1U]};
	const struct remappr_joy_cal *ref[2] = {&cal[x], &cal[x + 1U]};

	remappr_joy_rim_sample(&rim[pair], r, ref);
}

#if defined(CONFIG_REMAPPR_POWER)
/* The axes are a quiet input: the power service ignores their events (ADC
 * noise on an untouched stick), and a real move counts here instead — one past
 * the activity band (a share of the calibrated range, or the noise filter if
 * wider) from where activity last counted. The first sample only sets the
 * mark. */
/* An input held away from its rest (a stick off centre, a trigger pulled) and
 * held steady sends nothing more, so the device would sleep under it and stop
 * sampling: the host keeps the deflection, and letting go reports nothing. So
 * while any input is off rest the axes hold the power level at IDLE or above.
 * Off rest: past the activity band from the calibrated centre (the rest a
 * calibration takes) and outside the deadzone (the host sees it deflected).
 * Letting go of the last one is activity: the clock runs from it. */
static void rest_track(uint8_t i, int16_t h, const struct remappr_joy_cal *k, int32_t band)
{
	const bool was = off_rest != 0U;
	const bool off = abs((int32_t)h - (int32_t)k->centre) > band && remappr_axes_value(i) != 0;

	WRITE_BIT(off_rest, i, off);
	if (was == (off_rest != 0U)) {
		return;
	}
	remappr_power_svc_hold(!was);
	if (was) {
		remappr_power_svc_activity();
	}
}

static void activity_track(uint8_t i, bool first, int16_t h, const struct remappr_joy_cal *k)
{
	const int32_t span = (int32_t)k->max - (int32_t)k->min;
	const int32_t band = MAX((int32_t)k->fuzz,
				 span * CONFIG_REMAPPR_ANALOG_AXIS_ACTIVITY_PCT / 100);

	rest_track(i, h, k, band);
	if (!first && abs((int32_t)h - (int32_t)moved_from[i]) <= band) {
		return;
	}
	moved_from[i] = h;
	if (!first) {
		remappr_power_svc_activity();
	}
}

#define AA_QUIET(n) REMAPPR_POWER_QUIET_INPUT_DEFINE(analog_axis_quiet_##n, DEVICE_DT_INST_GET(n));
DT_INST_FOREACH_STATUS_OKAY(AA_QUIET)
#else
static inline void activity_track(uint8_t i, bool first, int16_t h,
				  const struct remappr_joy_cal *k)
{
	ARG_UNUSED(i);
	ARG_UNUSED(first);
	ARG_UNUSED(h);
	ARG_UNUSED(k);
}
#endif /* CONFIG_REMAPPR_POWER */

int remappr_axes_feed(const struct device *dev, uint16_t abs_code, int32_t value)
{
	for (uint8_t i = 0; i < AXIS_COUNT; i++) {
		if (axes[i].dev != dev || axes[i].code != abs_code) {
			continue;
		}

		const bool first = !(sampled & BIT(i));
		struct remappr_joy_cal k;
		int16_t h;

		sampled |= (uint8_t)BIT(i);
		raw[i] = (int16_t)CLAMP(value, INT16_MIN, INT16_MAX);
		K_SPINLOCK(&axes_lock) {
			held[i] = remappr_joy_defuzz(held[i], raw[i], cal[i].fuzz);
			h = held[i];
			k = cal[i];
		}
		activity_track(i, first, h, &k);
		remappr_joy_calib_sample(&capture[i], raw[i], k_uptime_get_32());
		rim_track(i);
		return i;
	}
	return -1;
}

bool remappr_axes_calibrating(void)
{
	for (uint8_t i = 0; i < AXIS_COUNT; i++) {
		if (capture[i].active) {
			return true;
		}
	}
	return false;
}

void remappr_axes_tick(void)
{
	const uint32_t now = k_uptime_get_32();

	for (uint8_t i = 0; i < AXIS_COUNT; i++) {
		remappr_joy_calib_tick(&capture[i], now);
	}
}

/* ---- settings ---------------------------------------------------------------- */

static const struct remappr_part_setting settings[] = {
	{.id = REMAPPR_SENSOR_AXIS_INVERT, .type = REMAPPR_PART_TYPE_BOOL,
	 .flags = REMAPPR_PART_FLAG_PER_CHANNEL, .name = "Invert"},
	{.id = REMAPPR_SENSOR_AXIS_RADIAL, .type = REMAPPR_PART_TYPE_BOOL,
	 .flags = REMAPPR_PART_FLAG_PER_CHANNEL, .name = "Radial"},
	{.id = REMAPPR_SENSOR_AXIS_CURVE, .type = REMAPPR_PART_TYPE_ENUM,
	 .flags = REMAPPR_PART_FLAG_PER_CHANNEL, .option_count = 4,
	 .options = {REMAPPR_SENSOR_CURVE_LINEAR, REMAPPR_SENSOR_CURVE_AGGRESSIVE,
		     REMAPPR_SENSOR_CURVE_RELAXED, REMAPPR_SENSOR_CURVE_PRECISE},
	 .name = "Curve"},
	{.id = REMAPPR_SENSOR_DEADZONE_INNER, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_PER_CHANNEL, .unit = REMAPPR_PART_UNIT_PERCENT,
	 .min = 0, .max = 99, .step = 1, .name = "Inner"},
	{.id = REMAPPR_SENSOR_DEADZONE_OUTER, .type = REMAPPR_PART_TYPE_INT,
	 .flags = REMAPPR_PART_FLAG_PER_CHANNEL, .unit = REMAPPR_PART_UNIT_PERCENT,
	 .min = 0, .max = 99, .step = 1, .name = "Outer"},
};
REMAPPR_PART_SETTINGS_FIT(settings);

/* @p next in place of input @p input's shaping, refused out of range (the
 * deadzones together under 100). */
static int axis_take(uint8_t input, const struct remappr_joy_axis_cfg *next)
{
	if (!remappr_joy_axis_cfg_ok(next)) {
		return -EINVAL;
	}
	K_SPINLOCK(&axes_lock) {
		shape[input] = *next;
	}
	generation++;
	return 0;
}

static int32_t get_invert(const struct remappr_joy_axis_cfg *c)
{
	return (c->flags & REMAPPR_JOY_AXIS_FLAG_INVERT) ? 1 : 0;
}

static int32_t get_radial(const struct remappr_joy_axis_cfg *c)
{
	return (c->flags & REMAPPR_JOY_AXIS_FLAG_RADIAL) ? 1 : 0;
}

static int32_t get_curve(const struct remappr_joy_axis_cfg *c)
{
	return c->curve;
}

static int32_t get_inner(const struct remappr_joy_axis_cfg *c)
{
	return c->inner_pct;
}

static int32_t get_outer(const struct remappr_joy_axis_cfg *c)
{
	return c->outer_pct;
}

static void put_invert(struct remappr_joy_axis_cfg *c, int32_t v)
{
	WRITE_BIT(c->flags, 0, v != 0); /* REMAPPR_JOY_AXIS_FLAG_INVERT */
}

static void put_radial(struct remappr_joy_axis_cfg *c, int32_t v)
{
	WRITE_BIT(c->flags, 1, v != 0); /* REMAPPR_JOY_AXIS_FLAG_RADIAL */
}

static void put_curve(struct remappr_joy_axis_cfg *c, int32_t v)
{
	c->curve = (uint8_t)v;
}

static void put_inner(struct remappr_joy_axis_cfg *c, int32_t v)
{
	c->inner_pct = (uint8_t)v;
}

static void put_outer(struct remappr_joy_axis_cfg *c, int32_t v)
{
	c->outer_pct = (uint8_t)v;
}

/* Each setting id onto its field of the shaping. */
static const struct {
	uint8_t id;
	int32_t (*get)(const struct remappr_joy_axis_cfg *c);
	void (*put)(struct remappr_joy_axis_cfg *c, int32_t v);
} fields[] = {
	{REMAPPR_SENSOR_AXIS_INVERT, get_invert, put_invert},
	{REMAPPR_SENSOR_AXIS_RADIAL, get_radial, put_radial},
	{REMAPPR_SENSOR_AXIS_CURVE, get_curve, put_curve},
	{REMAPPR_SENSOR_DEADZONE_INNER, get_inner, put_inner},
	{REMAPPR_SENSOR_DEADZONE_OUTER, get_outer, put_outer},
};

static int field_of(uint8_t id)
{
	for (size_t k = 0; k < ARRAY_SIZE(fields); k++) {
		if (fields[k].id == id) {
			return (int)k;
		}
	}
	return -EINVAL;
}

static int axis_get(uint8_t input, uint8_t id, int32_t *v)
{
	const int k = field_of(id);

	if (k < 0) {
		return k;
	}
	*v = fields[k].get(&shape[input]);
	return 0;
}

static int axis_put(uint8_t input, uint8_t id, int32_t v)
{
	const int k = field_of(id);
	struct remappr_joy_axis_cfg next = shape[input];

	if (k < 0) {
		return k;
	}
	fields[k].put(&next, v);
	return axis_take(input, &next);
}

static bool aa_ready(const struct device *dev)
{
	return device_is_ready(dev);
}

static int aa_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	const int input = input_of(dev, ch);

	return (input < 0) ? input : axis_get((uint8_t)input, id, value);
}

static int aa_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
		  int32_t *applied)
{
	const int input = input_of(dev, ch);
	int err = (input < 0) ? input : axis_put((uint8_t)input, id, value);

	return (err != 0) ? err : axis_get((uint8_t)input, id, applied);
}

int remappr_axes_preset(uint8_t input, uint8_t id, int32_t value)
{
	return (input < AXIS_COUNT) ? axis_put(input, id, value) : -ENOENT;
}

/* ---- the calibration procedure ---------------------------------------------- */

static const struct remappr_part_procedure procedures[] = {
	{.id = REMAPPR_SENSOR_PROC_AXIS_CALIBRATION, .phases = 2,
	 .flags = REMAPPR_PART_PROC_HAS_RESULT | REMAPPR_PART_PROC_PER_CHANNEL,
	 .name = "Calibration"},
};

/* The inputs [*first, *last) a step on channel @p ch covers. */
static int span(const struct device *dev, uint8_t ch, uint8_t *first, uint8_t *last)
{
	uint8_t count = 0U;

	if (range_of(dev, first, &count) != 0) {
		return -EINVAL;
	}
	if (ch == REMAPPR_PART_CH_ALL) {
		*last = *first + count;
		return 0;
	}
	if (ch >= count) {
		return -EINVAL;
	}
	*first += ch;
	*last = *first + 1U;
	return 0;
}

static void set_status(uint8_t first, uint8_t last, uint8_t state, uint8_t phase)
{
	for (uint8_t i = first; i < last; i++) {
		status[i] = (struct remappr_part_status){.state = state, .phase = phase};
	}
}

/* Keep what [first, last) reads with now, for UNDO. */
static void keep(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		prev[i] = cal[i];
		prev_set |= (uint8_t)BIT(i);
		WRITE_BIT(prev_calibrated, i, (calibrated & BIT(i)) != 0U);
	}
}

static bool all_running(uint8_t first, uint8_t last, uint8_t phase)
{
	for (uint8_t i = first; i < last; i++) {
		if (status[i].state != REMAPPR_PART_STATE_RUNNING || status[i].phase != phase) {
			return false;
		}
	}
	return true;
}

static int step_begin(uint8_t first, uint8_t last)
{
	const uint32_t now = k_uptime_get_32();

	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_begin(&capture[i], raw[i], now);
	}
	for (uint8_t p = first / 2U; p < PAIRS_MAX && 2U * p < last; p++) {
		remappr_joy_rim_reset(&rim[p]);
	}
	set_status(first, last, REMAPPR_PART_STATE_RUNNING, 1U);
	return 0;
}

/* Phase 1 → 2: the stick rests now, take the centre. */
static int take_centre(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		if (!capture[i].active) {
			return -EAGAIN;
		}
	}
	for (uint8_t i = first; i < last; i++) {
		(void)remappr_joy_calib_centre(&capture[i], raw[i]);
	}
	set_status(first, last, REMAPPR_PART_STATE_RUNNING, 2U);
	return 0;
}

/* Phase 2 → done: every capture finishes, or none is taken. */
static int finish(uint8_t first, uint8_t last)
{
	struct remappr_joy_calib trial[INPUTS_MAX];
	struct remappr_joy_cal out[INPUTS_MAX];

	memcpy(trial, capture, sizeof(trial));
	for (uint8_t i = first; i < last; i++) {
		if (remappr_joy_calib_finish(&trial[i], &out[i]) != REMAPPR_JOY_CALIB_OK) {
			return -EAGAIN;
		}
	}
	memcpy(capture, trial, sizeof(capture));
	keep(first, last);
	for (uint8_t i = first; i < last; i++) {
		K_SPINLOCK(&axes_lock) {
			cal[i] = out[i];
		}
		calibrated |= (uint8_t)BIT(i);
	}
	set_status(first, last, REMAPPR_PART_STATE_DONE, 0U);
	generation++;
	return 0;
}

static int step_next(uint8_t first, uint8_t last)
{
	if (all_running(first, last, 1U)) {
		return take_centre(first, last);
	}
	return all_running(first, last, 2U) ? finish(first, last) : -EINVAL;
}

static int step_cancel(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_cancel(&capture[i]);
	}
	set_status(first, last, REMAPPR_PART_STATE_IDLE, 0U);
	return 0;
}

static int step_reset(uint8_t first, uint8_t last)
{
	keep(first, last);
	for (uint8_t i = first; i < last; i++) {
		remappr_joy_calib_cancel(&capture[i]);
		K_SPINLOCK(&axes_lock) {
			cal[i] = board_cal(i);
		}
		calibrated &= (uint8_t)~BIT(i);
	}
	set_status(first, last, REMAPPR_PART_STATE_IDLE, 0U);
	generation++;
	return 0;
}

/* Swap each input's calibration with the one it replaced, so a second UNDO
 * goes forward again. Every input needs one, or none swaps. */
static int step_undo(uint8_t first, uint8_t last)
{
	for (uint8_t i = first; i < last; i++) {
		if (!(prev_set & BIT(i))) {
			return -EAGAIN;
		}
	}
	for (uint8_t i = first; i < last; i++) {
		const struct remappr_joy_cal was = cal[i];
		const bool was_own = (calibrated & BIT(i)) != 0U;

		remappr_joy_calib_cancel(&capture[i]);
		K_SPINLOCK(&axes_lock) {
			cal[i] = prev[i];
		}
		WRITE_BIT(calibrated, i, (prev_calibrated & BIT(i)) != 0U);
		prev[i] = was;
		WRITE_BIT(prev_calibrated, i, was_own);
	}
	set_status(first, last, REMAPPR_PART_STATE_IDLE, 0U);
	generation++;
	return 0;
}

static int (*const steps[])(uint8_t first, uint8_t last) = {
	[REMAPPR_PART_STEP_BEGIN] = step_begin,
	[REMAPPR_PART_STEP_NEXT] = step_next,
	[REMAPPR_PART_STEP_CANCEL] = step_cancel,
	[REMAPPR_PART_STEP_RESET] = step_reset,
	[REMAPPR_PART_STEP_UNDO] = step_undo,
};

static int aa_status(const struct device *dev, uint8_t ch, uint8_t proc,
		     struct remappr_part_status *st)
{
	uint8_t first = 0U;
	uint8_t last = 0U;

	if (proc != REMAPPR_SENSOR_PROC_AXIS_CALIBRATION || span(dev, ch, &first, &last) != 0) {
		return -EINVAL;
	}
	*st = status[first];
	return 0;
}

static int aa_run(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t step,
		  struct remappr_part_status *st)
{
	uint8_t first = 0U;
	uint8_t last = 0U;

	if (proc != REMAPPR_SENSOR_PROC_AXIS_CALIBRATION || step >= ARRAY_SIZE(steps) ||
	    span(dev, ch, &first, &last) != 0) {
		return -EINVAL;
	}

	const int err = steps[step](first, last);

	return (err != 0) ? err : aa_status(dev, ch, proc, st);
}

static bool aa_has_result(const struct device *dev, uint8_t ch, uint8_t proc)
{
	const int input = input_of(dev, ch);

	return proc == REMAPPR_SENSOR_PROC_AXIS_CALIBRATION && input >= 0 &&
	       remappr_axes_calibrated((uint8_t)input);
}

static int aa_export(const struct device *dev, uint8_t ch, uint8_t proc, uint8_t *buf,
		     size_t cap)
{
	const int input = input_of(dev, ch);

	if (!aa_has_result(dev, ch, proc)) {
		return -ENOENT;
	}
	if (cap < CAL_LEN) {
		return -ENOSPC;
	}
	sys_put_le16((uint16_t)cal[input].min, &buf[0]);
	sys_put_le16((uint16_t)cal[input].centre, &buf[2]);
	sys_put_le16((uint16_t)cal[input].max, &buf[4]);
	sys_put_le16(cal[input].fuzz, &buf[6]);
	return CAL_LEN;
}

void remappr_axes_take_cal(uint8_t input, const struct remappr_joy_cal *c)
{
	if (input >= AXIS_COUNT || !remappr_joy_cal_ok(c)) {
		return;
	}
	K_SPINLOCK(&axes_lock) {
		cal[input] = *c;
	}
	calibrated |= (uint8_t)BIT(input);
	rest_unsampled(input);
	generation++;
}

static int aa_import(const struct device *dev, uint8_t ch, uint8_t proc, const uint8_t *buf,
		     size_t len)
{
	const int input = input_of(dev, ch);

	if (proc != REMAPPR_SENSOR_PROC_AXIS_CALIBRATION || input < 0) {
		return -EINVAL;
	}
	if (buf == NULL || len == 0U) {
		K_SPINLOCK(&axes_lock) {
			cal[input] = board_cal((uint8_t)input);
		}
		calibrated &= (uint8_t)~BIT(input);
		rest_unsampled((uint8_t)input);
		return 0;
	}

	const struct remappr_joy_cal c = {
		.min = (int16_t)sys_get_le16(&buf[0]),
		.centre = (int16_t)sys_get_le16(&buf[2]),
		.max = (int16_t)sys_get_le16(&buf[4]),
		.fuzz = sys_get_le16(&buf[6]),
	};

	if (len != CAL_LEN || !remappr_joy_cal_ok(&c)) {
		return -EINVAL;
	}
	remappr_axes_take_cal((uint8_t)input, &c);
	return 0;
}

/* ---- suggestions and readings ------------------------------------------------ */

/* Centred and no longer capturing. */
static bool finished(uint8_t input)
{
	return capture[input].centred && !capture[input].active;
}

/* The deadzones input @p i's capture suggests: its stick's, measured as one,
 * when it is a radial stick and both its inputs finished; else its own. */
static void suggest_one(uint8_t i, struct remappr_joy_suggest *s)
{
	const uint8_t x = (uint8_t)(i & ~1U);

	if (!finished(i)) {
		return;
	}
	if (pair_radial(x) && finished(x) && finished(x + 1U)) {
		const struct remappr_joy_calib *c[2] = {&capture[x], &capture[x + 1U]};
		const struct remappr_joy_cal *k[2] = {&cal[x], &cal[x + 1U]};

		remappr_joy_calib_suggest_stick(c, k, &rim[x / 2U], s);
		return;
	}
	remappr_joy_calib_suggest(&capture[i], &cal[i], s);
}

static int aa_suggest(const struct device *dev, uint8_t ch, uint8_t proc,
		      struct remappr_part_suggestion *out, uint8_t max)
{
	const int input = input_of(dev, ch);
	struct remappr_joy_suggest s = {REMAPPR_JOY_SUGGEST_NONE, REMAPPR_JOY_SUGGEST_NONE};
	uint8_t n = 0U;

	if (proc != REMAPPR_SENSOR_PROC_AXIS_CALIBRATION || input < 0) {
		return -EINVAL;
	}
	suggest_one((uint8_t)input, &s);
	if (s.inner_pct != REMAPPR_JOY_SUGGEST_NONE && n < max) {
		out[n++] = (struct remappr_part_suggestion){REMAPPR_SENSOR_DEADZONE_INNER,
							    s.inner_pct};
	}
	if (s.outer_pct != REMAPPR_JOY_SUGGEST_NONE && n < max) {
		out[n++] = (struct remappr_part_suggestion){REMAPPR_SENSOR_DEADZONE_OUTER,
							    s.outer_pct};
	}
	return n;
}

static const struct remappr_part_metric metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_RAW, .max = INT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_CAL_MIN, .max = INT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_CAL_CENTRE, .max = INT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_CAL_MAX, .max = INT16_MAX},
	{.id = REMAPPR_SENSOR_METRIC_FUZZ, .max = UINT16_MAX},
};

static int aa_metrics(const struct device *dev, uint8_t ch, int32_t *values)
{
	const int input = input_of(dev, ch);

	if (input < 0) {
		return -EINVAL;
	}
	values[0] = raw[input];
	values[1] = cal[input].min;
	values[2] = cal[input].centre;
	values[3] = cal[input].max;
	values[4] = cal[input].fuzz;
	return 0;
}

/* A stick wakes nothing: asleep or off its driver stops sampling (the device's
 * buttons wake it). Active and idle it keeps sampling, so moving it counts. An
 * input held off rest keeps the level at IDLE (rest_track), so a deflected
 * stick is never suspended. */
static int aa_power(const struct device *dev, enum remappr_power_level level)
{
#if defined(CONFIG_PM_DEVICE)
	const enum pm_device_action act = (level >= REMAPPR_POWER_SLEEP)
						  ? PM_DEVICE_ACTION_SUSPEND
						  : PM_DEVICE_ACTION_RESUME;
	const int err = pm_device_action_run(dev, act);

	return (err == -EALREADY) ? 0 : err;
#else
	ARG_UNUSED(dev);
	ARG_UNUSED(level);
	return 0; /* no device PM in this build: it keeps sampling */
#endif
}

static const struct remappr_part_api aa_api = {
	.ready = aa_ready,
	.get = aa_get,
	.set = aa_set,
	.run = aa_run,
	.status = aa_status,
	.metrics = aa_metrics,
	.result_export = aa_export,
	.result_import = aa_import,
	.has_result = aa_has_result,
	.suggest = aa_suggest,
	.power = aa_power,
};

/* ---- one registry entry per analog-axis node --------------------------------- */

#define AA_IO(n)                                                                                   \
	static const struct remappr_part_io aa_io_##n[] = {                                        \
		{.kind = REMAPPR_PART_IO_ABS,                                                      \
		 .count = DT_INST_CHILD_NUM_STATUS_OKAY(n),                                        \
		 .a = 16},                                                                         \
	};

#define AA_DESC(n)                                                                                 \
	static const struct remappr_part_desc aa_desc_##n = {                                      \
		.name = "Axes",                                                                    \
		.cls = REMAPPR_SENSOR_CLASS_ANALOG,                                                \
		.channels = DT_INST_CHILD_NUM_STATUS_OKAY(n),                                      \
		.io = aa_io_##n,                                                                   \
		.io_count = 1,                                                                     \
		.settings = settings,                                                              \
		.setting_count = ARRAY_SIZE(settings),                                             \
		.procedures = procedures,                                                          \
		.procedure_count = ARRAY_SIZE(procedures),                                         \
		.metrics = metrics,                                                                \
		.metric_count = ARRAY_SIZE(metrics),                                               \
	};

#define AA_PART(n)                                                                                 \
	AA_IO(n)                                                                                   \
	AA_DESC(n)                                                                                 \
	REMAPPR_PART_DEFINE(analog_axis_part_##n, .desc = &aa_desc_##n,                            \
			    .dev = DEVICE_DT_INST_GET(n), .api = &aa_api);

DT_INST_FOREACH_STATUS_OKAY(AA_PART)
