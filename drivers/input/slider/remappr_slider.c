// Pattern check: no GoF pattern (-) — rejected — one Zephyr input driver: a poll work item, an ADC read and the pure lib/ui/input mapping; nothing varies to abstract.
/*
 * Remappr analog slider — input driver (<remappr/slider_input.h>).
 *
 * Each `remappr,slider` node is one input device. A delayable work item reads
 * the wiper every read period (16x hardware oversampling smooths what a
 * breadboarded wiper picks up; the ADC calibrates on the first read and after
 * each resume, not on every sample), maps the raw count
 * over the travel with remappr_ui_slider_scale() and reports a change past the
 * deadband (remappr_ui_slider_gate) as REMAPPR_SLIDER_ABS_CODE. A calibration
 * sweep, while it runs, records the ends the wiper reaches; a rest capture
 * records how far the reading wanders while nobody touches it.
 *
 * The settings are changed from the control thread while the work item reads:
 * one spinlock per slider guards the state; the ADC read itself runs outside it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_slider

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/slider_input.h>
#include <remappr/ui_input.h>

LOG_MODULE_REGISTER(remappr_slider, CONFIG_INPUT_LOG_LEVEL);

#define FALLBACK_FULL 4095U

struct slider_config {
	struct adc_dt_spec adc;
	uint16_t period_ms;
	uint8_t deadband;
};

/* The median still holds a read from before a capture began until one more read
 * has come in (after two, the median of three lies within the new reads), so a
 * capture drops that one: a sweep must not keep where the wiper was parked. */
#define SLIDER_CAPTURE_SKIP 1U

struct slider_data {
	const struct device *dev;
	struct k_work_delayable work;
	struct k_spinlock lock;
	struct remappr_ui_slider gate;
	/* Kept across a pause: the first read after a resume calibrates the
	 * ADC, and the reads before it outvote a bad one. */
	struct remappr_ui_slider_median median;
	struct remappr_ui_slider_map map;
	struct remappr_ui_slider_capture sweep;
	struct remappr_ui_slider_capture rest;
	uint16_t full;
	uint16_t raw;
	uint16_t period_ms;
	uint8_t deadband;
	uint8_t floor; /* the calibration's noise floor: the deadband is never below it */
	bool paused;
	bool calibrate; /* the next ADC read calibrates (after init and each resume) */
};

static int slider_read(const struct slider_config *cfg, uint16_t *raw, bool calibrate)
{
	struct adc_sequence seq = {
		.buffer = raw,
		.buffer_size = sizeof(*raw),
		.oversampling = 4U,
		.calibrate = calibrate,
	};
	const int err = adc_sequence_init_dt(&cfg->adc, &seq);

	return (err != 0) ? err : adc_read_dt(&cfg->adc, &seq);
}

/* One read, calibrating the ADC only when it is due (the first read after init
 * or after a resume from sleep): its offset does not move from one sample to
 * the next, and a calibration costs a conversion's time and power on every
 * read. A failed read leaves the calibration due. */
static int slider_sample(struct slider_data *data, uint16_t *raw)
{
	bool calibrate = false;

	K_SPINLOCK(&data->lock) {
		calibrate = data->calibrate;
		data->calibrate = false;
	}

	const int err = slider_read(data->dev->config, raw, calibrate);

	if (err != 0 && calibrate) {
		K_SPINLOCK(&data->lock) {
			data->calibrate = true;
		}
	}
	return err;
}

/* Take one sample: @return true and *@p val when it is to be reported. */
static bool slider_take(struct slider_data *data, uint16_t raw, uint8_t *val)
{
	bool report = false;

	K_SPINLOCK(&data->lock) {
		/* A single glitched read would cross a step boundary and back
		 * (a STEPS binding fired a down-up pair with nobody touching it). */
		const uint16_t med = remappr_ui_slider_median3(&data->median, raw);

		data->raw = raw;
		remappr_ui_slider_capture_feed(&data->sweep, med);
		remappr_ui_slider_capture_feed(&data->rest, med);
		report = remappr_ui_slider_gate(&data->gate,
						remappr_ui_slider_scale(med, &data->map),
						MAX(data->deadband, data->floor), val);
	}
	return report;
}

static void slider_work(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct slider_data *data = CONTAINER_OF(dwork, struct slider_data, work);
	uint16_t raw = 0U;
	uint8_t val = 0U;
	bool paused = false;
	uint16_t period = 0U;

	if (slider_sample(data, &raw) == 0 && slider_take(data, raw, &val)) {
		(void)input_report_abs(data->dev, REMAPPR_SLIDER_ABS_CODE, val, true, K_NO_WAIT);
	}
	K_SPINLOCK(&data->lock) {
		paused = data->paused;
		period = data->period_ms;
	}
	if (!paused) {
		(void)k_work_schedule(&data->work, K_MSEC(period));
	}
}

/* The next sample reports even when it did not move (the mapping changed).
 * Lock held. */
static void republish(struct slider_data *data)
{
	remappr_ui_slider_reset(&data->gate);
}

int remappr_slider_set_period(const struct device *dev, uint16_t period_ms)
{
	struct slider_data *data = dev->data;

	if (period_ms == 0U) {
		return -EINVAL;
	}
	K_SPINLOCK(&data->lock) {
		data->period_ms = period_ms;
	}
	return 0;
}

uint16_t remappr_slider_period(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->period_ms;
}

int remappr_slider_set_deadband(const struct device *dev, uint8_t deadband)
{
	struct slider_data *data = dev->data;

	if (deadband == 0U) {
		return -EINVAL;
	}
	K_SPINLOCK(&data->lock) {
		data->deadband = deadband;
	}
	return 0;
}

int remappr_slider_set_floor(const struct device *dev, uint8_t floor)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		data->floor = floor;
	}
	return 0;
}

uint8_t remappr_slider_floor(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->floor;
}

uint8_t remappr_slider_deadband(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->deadband;
}

int remappr_slider_set_invert(const struct device *dev, bool invert)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		data->map.invert = invert;
		republish(data);
	}
	return 0;
}

bool remappr_slider_inverted(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->map.invert;
}

int remappr_slider_set_range(const struct device *dev, uint16_t lo, uint16_t hi)
{
	struct slider_data *data = dev->data;

	if (lo >= hi || hi > data->full) {
		return -EINVAL;
	}
	K_SPINLOCK(&data->lock) {
		data->map.lo = lo;
		data->map.hi = hi;
		republish(data);
	}
	return 0;
}

void remappr_slider_range(const struct device *dev, uint16_t *lo, uint16_t *hi)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		*lo = data->map.lo;
		*hi = data->map.hi;
	}
}

uint16_t remappr_slider_full_scale(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->full;
}

uint16_t remappr_slider_raw(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->raw;
}

int remappr_slider_sweep_begin(const struct device *dev)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		remappr_ui_slider_capture_begin(&data->sweep);
		data->sweep.skip = SLIDER_CAPTURE_SKIP;
	}
	return 0;
}

int remappr_slider_sweep_finish(const struct device *dev, uint16_t *lo, uint16_t *hi)
{
	struct slider_data *data = dev->data;
	const uint16_t span = data->full / REMAPPR_SLIDER_MIN_SPAN_DIV;
	bool taken = false;

	K_SPINLOCK(&data->lock) {
		taken = remappr_ui_slider_capture_finish(&data->sweep, span, lo, hi);
	}
	return taken ? 0 : -EAGAIN;
}

void remappr_slider_sweep_cancel(const struct device *dev)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		remappr_ui_slider_capture_cancel(&data->sweep);
	}
}

int remappr_slider_rest_begin(const struct device *dev)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		remappr_ui_slider_capture_begin(&data->rest);
		data->rest.skip = SLIDER_CAPTURE_SKIP;
	}
	return 0;
}

int remappr_slider_rest_spread(const struct device *dev, uint16_t *spread)
{
	struct slider_data *data = dev->data;
	bool seen = false;

	K_SPINLOCK(&data->lock) {
		seen = remappr_ui_slider_capture_spread(&data->rest, spread);
	}
	return seen ? 0 : -EAGAIN;
}

void remappr_slider_rest_cancel(const struct device *dev)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		remappr_ui_slider_capture_cancel(&data->rest);
	}
}

bool remappr_slider_sweeping(const struct device *dev)
{
	const struct slider_data *data = dev->data;

	return data->sweep.active;
}

void remappr_slider_pause(const struct device *dev)
{
	struct slider_data *data = dev->data;

	K_SPINLOCK(&data->lock) {
		data->paused = true;
	}
	(void)k_work_cancel_delayable(&data->work);
}

void remappr_slider_resume(const struct device *dev)
{
	struct slider_data *data = dev->data;
	bool was = false;

	K_SPINLOCK(&data->lock) {
		was = data->paused;
		data->paused = false;
		/* The ADC may have been powered down while asleep. */
		data->calibrate = data->calibrate || was;
		republish(data);
	}
	if (was) {
		(void)k_work_schedule(&data->work, K_NO_WAIT);
	}
}

static int slider_init(const struct device *dev)
{
	const struct slider_config *cfg = dev->config;
	struct slider_data *data = dev->data;
	const uint8_t bits = cfg->adc.resolution;

	data->dev = dev;
	data->full = (bits > 0U && bits < 16U) ? (uint16_t)((1U << bits) - 1U) : FALLBACK_FULL;
	data->map = (struct remappr_ui_slider_map){.lo = 0U, .hi = data->full};
	data->period_ms = cfg->period_ms;
	data->deadband = cfg->deadband;
	data->calibrate = true;
	remappr_ui_slider_reset(&data->gate);
	k_work_init_delayable(&data->work, slider_work);

	if (!adc_is_ready_dt(&cfg->adc)) {
		LOG_ERR("%s: ADC not ready", dev->name);
		return -ENODEV;
	}

	const int err = adc_channel_setup_dt(&cfg->adc);

	if (err != 0) {
		LOG_ERR("%s: ADC channel setup failed (%d)", dev->name, err);
		return err;
	}
	(void)k_work_schedule(&data->work, K_NO_WAIT);
	return 0;
}

#define SLIDER_DEFINE(n)                                                                           \
	static const struct slider_config slider_cfg_##n = {                                       \
		.adc = ADC_DT_SPEC_INST_GET(n),                                                    \
		.period_ms = DT_INST_PROP(n, poll_ms),                                             \
		.deadband = DT_INST_PROP(n, deadband),                                             \
	};                                                                                         \
	static struct slider_data slider_data_##n;                                                 \
	DEVICE_DT_INST_DEFINE(n, slider_init, NULL, &slider_data_##n, &slider_cfg_##n,             \
			      POST_KERNEL, CONFIG_INPUT_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(SLIDER_DEFINE)
