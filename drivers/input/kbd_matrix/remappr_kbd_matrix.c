/*
 * Remappr GPIO keyboard matrix driver with a runtime diode-direction.
 *
 * A polled direct-drive GPIO matrix. The board lists its LOGICAL row-gpios and
 * col-gpios plus a `diode-direction` (col2row | row2col); this driver decides at
 * runtime which group to drive (strobe outputs) and which to sense (inputs), and
 * always reports events in LOGICAL (row, col) coordinates. So the child
 * input-keymap is authored once in natural row/col order and a board flips scan
 * direction with one property — no keymap transpose, no preprocessor branches.
 * This is a `diode-direction` authoring model on top of Zephyr's input
 * subsystem (events feed a standard `input-keymap` child, exactly like the stock
 * gpio-kbd-matrix driver).
 *
 * Polling-only by design: it avoids the GPIO interrupt path entirely, so it works
 * on SoCs whose EXTI lines are shared by pin index across ports (e.g. STM32U5,
 * where matrix row interrupts would collide with other peripherals).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT remappr_kbd_matrix

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <remappr/kbd_matrix.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_kbd_matrix, CONFIG_INPUT_LOG_LEVEL);

/* The scan runs on its own work queue: on the system workqueue it busy-waited
 * the settle time per strobe in front of everything else there, and queued
 * behind BLE work (bond erases), the LED publish and the power tick, which
 * delayed and jittered every key. */
K_THREAD_STACK_DEFINE(rkm_wq_stack, CONFIG_REMAPPR_KBD_MATRIX_WORKQ_STACK_SIZE);
static struct k_work_q rkm_wq;
static atomic_t rkm_wq_started;

static void rkm_wq_start(void)
{
	if (!atomic_cas(&rkm_wq_started, 0, 1)) {
		return;
	}

	const struct k_work_queue_config cfg = {.name = "kbd_matrix"};

	k_work_queue_start(&rkm_wq, rkm_wq_stack, K_THREAD_STACK_SIZEOF(rkm_wq_stack),
			   CONFIG_REMAPPR_KBD_MATRIX_WORKQ_PRIORITY, &cfg);
}

static int rkm_reschedule(struct k_work_delayable *dwork, k_timeout_t delay)
{
	return k_work_reschedule_for_queue(&rkm_wq, dwork, delay);
}

struct rkm_config {
	const struct gpio_dt_spec *rows; /* logical row gpios */
	const struct gpio_dt_spec *cols; /* logical col gpios */
	uint8_t num_rows;
	uint8_t num_cols;
	bool row2col;            /* true: drive rows, sense cols; false: col2row */
	uint16_t settle_us;
	/* Devicetree boot defaults; a runtime set_*() of 0 restores these (§20). */
	uint16_t debounce_press_ms;
	uint16_t debounce_release_ms;
	uint16_t poll_period_ms;
	uint16_t sleep_poll_ms;
	bool eager_press; /* debounce-press-mode = "eager" */
};

/* Per-slot scan state, one byte: the settled pressed state in the top bit and
 * the debounce counter (opposite-state reads so far) in the low seven. */
#define RKM_PRESSED BIT(7)
#define RKM_DEB_MAX 0x7FU

struct rkm_data {
	const struct device *dev;
	struct k_work_delayable work;
	uint8_t *slot;    /* per-slot RKM_PRESSED | counter, len num_rows*num_cols */
	uint16_t poll_period_ms; /* live scan cadence (§20)                      */
	/* Live debounce windows in ms (§20). Kept in ms, not ticks, so a cadence
	 * change requantizes exactly instead of compounding rounding. */
	uint16_t press_ms;
	uint16_t release_ms;
	uint16_t sleep_poll_ms; /* scan cadence while asleep                   */
	bool asleep;            /* power SLEEP: scan at sleep_poll_ms          */
	uint8_t press_ticks;
	uint8_t release_ticks;
	/* Eager press: a press is reported on the first active read, and only a
	 * release is debounced (a bounce right after the press is a run of short
	 * inactive reads, which the release window already ignores). Deferred:
	 * a press waits press_ms of active reads, filtering a noise spike at the
	 * cost of that much latency on every key. */
	bool eager_press;
};

/* Drive group = the strobed outputs; sense group = the read inputs. */
static inline const struct gpio_dt_spec *rkm_drive(const struct rkm_config *cfg)
{
	return cfg->row2col ? cfg->rows : cfg->cols;
}
static inline const struct gpio_dt_spec *rkm_sense(const struct rkm_config *cfg)
{
	return cfg->row2col ? cfg->cols : cfg->rows;
}
static inline uint8_t rkm_num_drive(const struct rkm_config *cfg)
{
	return cfg->row2col ? cfg->num_rows : cfg->num_cols;
}
static inline uint8_t rkm_num_sense(const struct rkm_config *cfg)
{
	return cfg->row2col ? cfg->num_cols : cfg->num_rows;
}

/* Fold a (drive index, sense index) pair into the LOGICAL (row, col) slot. In
 * row2col the driven line is the row and the sensed line is the col; in col2row
 * it is the reverse. This is the normalization that lets the keymap stay natural
 * regardless of scan direction. */
static inline uint16_t rkm_slot(const struct rkm_config *cfg, uint8_t drive_idx,
				uint8_t sense_idx)
{
	uint8_t row = cfg->row2col ? drive_idx : sense_idx;
	uint8_t col = cfg->row2col ? sense_idx : drive_idx;

	return (uint16_t)row * cfg->num_cols + col;
}

static void rkm_report(const struct device *dev, uint8_t row, uint8_t col,
		       bool pressed)
{
	input_report_abs(dev, INPUT_ABS_X, col, false, K_FOREVER);
	input_report_abs(dev, INPUT_ABS_Y, row, false, K_FOREVER);
	input_report_key(dev, INPUT_BTN_TOUCH, pressed, true, K_FOREVER);
}

static void rkm_scan(const struct device *dev)
{
	const struct rkm_config *cfg = dev->config;
	struct rkm_data *data = dev->data;
	const struct gpio_dt_spec *drive = rkm_drive(cfg);
	const struct gpio_dt_spec *sense = rkm_sense(cfg);
	uint8_t n_drive = rkm_num_drive(cfg);
	uint8_t n_sense = rkm_num_sense(cfg);

	for (uint8_t o = 0; o < n_drive; o++) {
		gpio_pin_set_dt(&drive[o], 1); /* strobe active (logical) */
		if (cfg->settle_us) {
			k_busy_wait(cfg->settle_us);
		}

		for (uint8_t i = 0; i < n_sense; i++) {
			bool active = gpio_pin_get_dt(&sense[i]) > 0;
			uint8_t *st = &data->slot[rkm_slot(cfg, o, i)];
			bool pressed = (*st & RKM_PRESSED) != 0U;

			if (active == pressed) {
				*st &= RKM_PRESSED; /* stable, reset counter */
				continue;
			}

			/* Changing: count stable opposite-state reads. */
			uint8_t need = active ? data->press_ticks
					      : data->release_ticks;
			uint8_t count = (uint8_t)((*st & RKM_DEB_MAX) + 1U);

			if (count < need) {
				*st = (uint8_t)((*st & RKM_PRESSED) | count);
				continue;
			}

			*st = active ? RKM_PRESSED : 0U;
			rkm_report(dev, cfg->row2col ? o : i,
				   cfg->row2col ? i : o, active);
		}

		gpio_pin_set_dt(&drive[o], 0); /* strobe inactive */
	}
}

/* ms -> whole poll periods, >= 1 tick, capped to the 7-bit counter range. Takes
 * the live poll period (mutable, §20) so a retune requantizes against the new
 * cadence. */
static uint8_t rkm_debounce_ticks(uint16_t poll_period_ms, uint32_t ms)
{
	uint32_t ticks = DIV_ROUND_UP(ms, MAX(1U, poll_period_ms));

	return (uint8_t)CLAMP(ticks, 1U, RKM_DEB_MAX);
}

static void rkm_requantize(struct rkm_data *data)
{
	data->press_ticks = data->eager_press
				    ? 1U
				    : rkm_debounce_ticks(data->poll_period_ms, data->press_ms);
	data->release_ticks = rkm_debounce_ticks(data->poll_period_ms, data->release_ms);
}

int remappr_kbd_matrix_set_debounce(const struct device *dev,
				    uint16_t press_ms, uint16_t release_ms)
{
	const struct rkm_config *cfg = dev->config;
	struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}

	/* 0 = the devicetree boot default, so a config that carries no override
	 * undoes a previous config's tuning instead of inheriting it. */
	press_ms = (press_ms != 0U) ? press_ms : cfg->debounce_press_ms;
	release_ms = (release_ms != 0U) ? release_ms : cfg->debounce_release_ms;
	if (press_ms == data->press_ms && release_ms == data->release_ms) {
		return 0; /* every COMMIT re-applies: stay quiet when nothing changed */
	}
	data->press_ms = press_ms;
	data->release_ms = release_ms;
	rkm_requantize(data);
	/* Milliseconds only: the tick counts depend on the poll period, which the
	 * caller usually retunes next (its line reports the final ticks). */
	LOG_INF("debounce retuned: press %u ms, release %u ms", press_ms, release_ms);
	return 0;
}

/* Retune the scan cadence at runtime (§20). Reschedules the poll work to the new
 * period and requantizes both debounce tick counts from the stored millisecond
 * windows, so the wall-clock debounce is preserved across the change. Safe to
 * call while scanning: the reschedule and single-byte tick writes race at worst
 * one poll early/late. */
int remappr_kbd_matrix_set_poll_period(const struct device *dev,
				       uint16_t period_ms)
{
	const struct rkm_config *cfg = dev->config;
	struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}

	/* 0 = the devicetree boot default (see set_debounce). */
	period_ms = (period_ms != 0U) ? period_ms : cfg->poll_period_ms;
	if (period_ms == data->poll_period_ms) {
		return 0; /* unchanged: the running poll keeps its cadence */
	}
	data->poll_period_ms = period_ms;
	rkm_requantize(data);

	rkm_reschedule(&data->work, K_MSEC(period_ms));
	LOG_INF("poll period retuned: %u ms (press %u, release %u ticks)",
		period_ms, data->press_ticks, data->release_ticks);
	return 0;
}

int remappr_kbd_matrix_set_press_mode(const struct device *dev,
				      enum remappr_kbd_press_mode mode)
{
	const struct rkm_config *cfg = dev->config;
	struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	if (mode > REMAPPR_KBD_PRESS_DEFER) {
		return -EINVAL;
	}

	const bool eager = (mode == REMAPPR_KBD_PRESS_DEFAULT) ? cfg->eager_press
							       : (mode == REMAPPR_KBD_PRESS_EAGER);

	if (eager == data->eager_press) {
		return 0;
	}
	data->eager_press = eager;
	rkm_requantize(data);
	LOG_INF("press debounce: %s", eager ? "eager" : "deferred");
	return 0;
}

int remappr_kbd_matrix_get_timing(const struct device *dev,
				  struct remappr_kbd_matrix_timing *out)
{
	const struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	*out = (struct remappr_kbd_matrix_timing){
		.poll_period_ms = data->poll_period_ms,
		.press_ms = data->press_ms,
		.release_ms = data->release_ms,
		.sleep_poll_ms = data->sleep_poll_ms,
		.eager_press = data->eager_press,
	};
	return 0;
}

/* Any key pressed or mid-debounce: the matrix is in use. */
static bool rkm_busy(const struct device *dev)
{
	const struct rkm_config *cfg = dev->config;
	const struct rkm_data *data = dev->data;

	for (size_t i = 0; i < (size_t)cfg->num_rows * cfg->num_cols; i++) {
		if (data->slot[i] != 0U) {
			return true;
		}
	}
	return false;
}

static void rkm_work_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct rkm_data *data = CONTAINER_OF(dwork, struct rkm_data, work);

	rkm_scan(data->dev);
	if (data->asleep && rkm_busy(data->dev)) {
		data->asleep = false; /* a key woke us: debounce it at full speed */
	}
	rkm_reschedule(&data->work, K_MSEC(data->asleep ? data->sleep_poll_ms
							   : data->poll_period_ms));
}

int remappr_kbd_matrix_set_sleep_poll(const struct device *dev, uint16_t period_ms)
{
	const struct rkm_config *cfg = dev->config;
	struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	data->sleep_poll_ms = (period_ms != 0U) ? period_ms : cfg->sleep_poll_ms;
	return 0;
}

int remappr_kbd_matrix_set_sleep(const struct device *dev, bool sleep)
{
	struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	data->asleep = sleep;
	if (!sleep) {
		rkm_reschedule(&data->work, K_MSEC(data->poll_period_ms));
	}
	return 0;
}

int remappr_kbd_matrix_off_pins(const struct device *dev, struct remappr_kbd_matrix_off_pins *out)
{
	const struct rkm_config *cfg = dev->config;

	*out = (struct remappr_kbd_matrix_off_pins){
		.sense = rkm_sense(cfg),
		.num_sense = rkm_num_sense(cfg),
		.drive = rkm_drive(cfg),
		.num_drive = rkm_num_drive(cfg),
	};
	return 0;
}

int remappr_kbd_matrix_prepare_off(const struct device *dev)
{
	struct rkm_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	(void)k_work_cancel_delayable(&data->work);
	if (rkm_busy(dev)) {
		rkm_reschedule(&data->work, K_MSEC(data->poll_period_ms));
		return -EBUSY;
	}
	return 0;
}

void remappr_kbd_matrix_cancel_off(const struct device *dev)
{
	struct rkm_data *data = dev->data;

	rkm_reschedule(&data->work, K_MSEC(data->asleep ? data->sleep_poll_ms
							   : data->poll_period_ms));
}

static int rkm_init(const struct device *dev)
{
	const struct rkm_config *cfg = dev->config;
	struct rkm_data *data = dev->data;
	const struct gpio_dt_spec *drive = rkm_drive(cfg);
	const struct gpio_dt_spec *sense = rkm_sense(cfg);
	int err;

	data->dev = dev;
	data->poll_period_ms = cfg->poll_period_ms;
	data->sleep_poll_ms = cfg->sleep_poll_ms;
	data->press_ms = cfg->debounce_press_ms;
	data->release_ms = cfg->debounce_release_ms;
	data->eager_press = cfg->eager_press;
	rkm_requantize(data);

	for (uint8_t i = 0; i < rkm_num_drive(cfg); i++) {
		if (!gpio_is_ready_dt(&drive[i])) {
			LOG_ERR("drive gpio %u not ready", i);
			return -ENODEV;
		}
		err = gpio_pin_configure_dt(&drive[i], GPIO_OUTPUT_INACTIVE);
		if (err) {
			LOG_ERR("drive gpio %u config: %d", i, err);
			return err;
		}
	}
	for (uint8_t i = 0; i < rkm_num_sense(cfg); i++) {
		if (!gpio_is_ready_dt(&sense[i])) {
			LOG_ERR("sense gpio %u not ready", i);
			return -ENODEV;
		}
		err = gpio_pin_configure_dt(&sense[i], GPIO_INPUT);
		if (err) {
			LOG_ERR("sense gpio %u config: %d", i, err);
			return err;
		}
	}

	rkm_wq_start();
	k_work_init_delayable(&data->work, rkm_work_handler);
	return rkm_reschedule(&data->work, K_MSEC(data->poll_period_ms)) < 0
		       ? -EIO
		       : 0;
}

#define RKM_GPIO(node_id, prop, idx) GPIO_DT_SPEC_GET_BY_IDX(node_id, prop, idx),

#define RKM_INIT(n)                                                            \
	static const struct gpio_dt_spec rkm_rows_##n[] = {                    \
		DT_INST_FOREACH_PROP_ELEM(n, row_gpios, RKM_GPIO)};            \
	static const struct gpio_dt_spec rkm_cols_##n[] = {                    \
		DT_INST_FOREACH_PROP_ELEM(n, col_gpios, RKM_GPIO)};            \
	static uint8_t rkm_slot_##n[DT_INST_PROP_LEN(n, row_gpios) *           \
				    DT_INST_PROP_LEN(n, col_gpios)];          \
	static struct rkm_data rkm_data_##n = {                               \
		.slot = rkm_slot_##n,                                          \
	};                                                                    \
	static const struct rkm_config rkm_config_##n = {                     \
		.rows = rkm_rows_##n,                                          \
		.cols = rkm_cols_##n,                                          \
		.num_rows = DT_INST_PROP_LEN(n, row_gpios),                    \
		.num_cols = DT_INST_PROP_LEN(n, col_gpios),                    \
		.row2col = DT_INST_ENUM_IDX(n, diode_direction) == 1,         \
		.settle_us = DT_INST_PROP(n, settle_time_us),                 \
		.debounce_press_ms = DT_INST_PROP(n, debounce_press_ms),      \
		.debounce_release_ms = DT_INST_PROP(n, debounce_release_ms),  \
		.poll_period_ms = DT_INST_PROP(n, poll_period_ms),            \
		.sleep_poll_ms = DT_INST_PROP(n, sleep_poll_period_ms),        \
		.eager_press = DT_INST_ENUM_IDX(n, debounce_press_mode) == 0, \
	};                                                                    \
	DEVICE_DT_INST_DEFINE(n, rkm_init, NULL, &rkm_data_##n,               \
			      &rkm_config_##n, POST_KERNEL,                   \
			      CONFIG_INPUT_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(RKM_INIT)
