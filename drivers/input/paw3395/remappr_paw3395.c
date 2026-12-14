// Pattern check: Facade (Tier 1) — applied — the datasheet's settings and procedures behind one device API; init stages stay a Dispatch Map (Tier 0).
/*
 * PixArt PAW3395 optical motion sensor, SPI (docs/plans/paw3395-driver-plan.md).
 *
 * The bus side of lib/paw3395: that core says what to write, read and wait;
 * this driver does it. Power-up runs on a delayable work item (supplies, reset,
 * ID check, the §6.2 setting with its poll, the board's setup) so boot never
 * waits on it; every work item runs on the driver's own work queue. Motion is
 * a level interrupt on the MOTION pin: the handler masks it and queues one
 * read, at most once per report period; the sensor
 * sums deltas in between, so a held line yields one sample per report. Each
 * sample is reported as the X axis, then the Y axis with sync set.
 *
 * Every other datasheet feature is a call in <remappr/paw3395.h>: the settings
 * live in RAM (data->cfg) and a change runs the lib's builder for that part;
 * procedures (RawData grab, shutdown, lift calibration, Chip_Observation) run
 * their §7 tables. One mutex serializes the bus; the motion work only tries
 * it, and comes back shortly when a procedure holds it.
 *
 * Chip select is held across the address, the tSRAD gap and the data of one
 * access (SPI_HOLD_ON_CS + SPI_LOCK_ON) and dropped by spi_release_dt().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT pixart_paw3395

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <remappr/paw3395.h>
#include <remappr/paw3395_proto.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_paw3395, CONFIG_INPUT_LOG_LEVEL);

#define PAW_SPI_OP                                                            \
	(SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB |             \
	 SPI_MODE_CPOL | SPI_MODE_CPHA | SPI_HOLD_ON_CS | SPI_LOCK_ON)

/* Waits up to this long are spun; longer ones sleep or reschedule. */
#define PAW_SPIN_MAX_US 100U
/* A sensor that does not answer its ID is retried this often, this far apart. */
#define PAW_ID_TRIES    3U
#define PAW_RETRY_MS    100U
#define PAW_PERIOD_MIN_US 125U
/* The motion work's retry while a procedure holds the bus. */
#define PAW_BUSY_RETRY_US 500U

/* Every work item of the driver runs on its own queue: motion reads come up to
 * once a report period (1 kHz by default) and the power-up sequence polls, so
 * on the system workqueue they ran in front of everything else there and
 * queued behind BLE work, the LED publish and the power tick. */
K_THREAD_STACK_DEFINE(paw_wq_stack, CONFIG_REMAPPR_PAW3395_WORKQ_STACK_SIZE);
static struct k_work_q paw_wq;
static atomic_t paw_wq_started;

static void paw_wq_start(void)
{
	if (!atomic_cas(&paw_wq_started, 0, 1)) {
		return;
	}

	const struct k_work_queue_config cfg = {.name = "paw3395"};

	k_work_queue_start(&paw_wq, paw_wq_stack, K_THREAD_STACK_SIZEOF(paw_wq_stack),
			   CONFIG_REMAPPR_PAW3395_WORKQ_PRIORITY, &cfg);
}

static int paw_reschedule(struct k_work_delayable *dwork, k_timeout_t delay)
{
	return k_work_reschedule_for_queue(&paw_wq, dwork, delay);
}

static int paw_schedule(struct k_work_delayable *dwork, k_timeout_t delay)
{
	return k_work_schedule_for_queue(&paw_wq, dwork, delay);
}

enum paw_stage {
	PAW_RESET = 0,
	PAW_CHECK_ID,
	PAW_POWER_UP,
	PAW_SETUP,
	PAW_RUNNING,
	PAW_FAILED,
	PAW_SHUTDOWN,
};

enum paw_aid {
	PAW_AID_NONE = 0,
	PAW_AID_COUNTING,
	PAW_AID_DONE,
};

struct paw_config {
	struct spi_dt_spec bus;
	struct gpio_dt_spec motion;
	struct gpio_dt_spec reset;
	uint16_t axis_x;
	uint16_t axis_y;
	struct remappr_paw3395_cfg setup;
};

struct paw_data {
	const struct device *dev;
	struct k_mutex lock; /* the bus, and every field below but the atomics */
	struct k_work_delayable init_work;
	struct k_work_delayable motion_work;
	struct k_work_delayable health_work;
	struct k_work_delayable diag_work;
	struct gpio_callback motion_cb;
	struct remappr_paw3395_seq seq;
	struct remappr_paw3395_step steps[REMAPPR_PAW3395_SETUP_MAX];
	uint8_t vars[REMAPPR_PAW3395_VAR_COUNT];
	struct remappr_paw3395_cfg cfg; /* in force, or applied at power-up */
	struct remappr_paw3395_stats stats;
	struct remappr_paw3395_aid aid;
	struct remappr_paw3395_lift_cal aid_cal;
	uint8_t aid_state;
	uint8_t last_read;
	uint8_t id_tries;
	uint8_t product_id;
	uint8_t revision_id;
	bool wait_due;     /* a precise wait sleeps; due_cyc is when it ends */
	uint32_t due_cyc;
	bool calibrating;  /* §7.5.1 between start and stop: bank 4, no motion */
	bool health_armed; /* Chip_Observation cleared, waiting Tdly_obs     */
	bool booted;
	atomic_t stage;
	atomic_t period_us;
	int64_t last_burst_us;
};

/* ---- bus ----------------------------------------------------------------- */

static int paw_xfer(const struct device *dev, const uint8_t *tx, size_t tx_len,
		    uint8_t *rx, size_t rx_len, uint32_t gap_us)
{
	const struct paw_config *cfg = dev->config;
	const struct spi_buf txb = {.buf = (void *)tx, .len = tx_len};
	const struct spi_buf_set txs = {.buffers = &txb, .count = 1};
	const struct spi_buf rxb = {.buf = rx, .len = rx_len};
	const struct spi_buf_set rxs = {.buffers = &rxb, .count = 1};
	int err = spi_write_dt(&cfg->bus, &txs);

	if (err == 0 && rx_len > 0U) {
		k_busy_wait(gap_us);
		err = spi_read_dt(&cfg->bus, &rxs);
	}
	k_busy_wait(REMAPPR_PAW3395_T_SCLK_NCS_W_US);
	int rel = spi_release_dt(&cfg->bus);

	return err != 0 ? err : rel;
}

static int paw_read(const struct device *dev, uint8_t reg, uint8_t *val)
{
	const uint8_t addr = reg & 0x7FU;
	int err = paw_xfer(dev, &addr, 1U, val, 1U, REMAPPR_PAW3395_T_SRAD_US);

	k_busy_wait(REMAPPR_PAW3395_T_AFTER_READ_US);
	return err;
}

static int paw_write(const struct device *dev, uint8_t reg, uint8_t val)
{
	const uint8_t buf[2] = {reg | 0x80U, val};
	int err = paw_xfer(dev, buf, sizeof(buf), NULL, 0U, 0U);

	k_busy_wait(REMAPPR_PAW3395_T_AFTER_WRITE_US);
	return err;
}

/* §5.7.2: address, tSRAD, up to 12 (or 15) bytes, NCS high >= tBEXIT. */
static int paw_burst(const struct device *dev, uint8_t *buf, size_t len)
{
	const uint8_t addr = REMAPPR_PAW3395_REG_MOTION_BURST;
	int err = paw_xfer(dev, &addr, 1U, buf, len, REMAPPR_PAW3395_T_SRAD_US);

	k_busy_wait(REMAPPR_PAW3395_T_BEXIT_US);
	return err;
}

/* §6.1 step 3: NCS high, then low, resets the serial port. Driven on the
 * chip-select line itself, so nothing is clocked (in shutdown only the
 * power-up command may be, §7.2). */
static void paw_ncs_reset(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;
	struct paw_data *data = dev->data;

	if (!spi_cs_is_gpio_dt(&cfg->bus)) {
		/* Hardware chip select: a throwaway read frames NCS instead. */
		(void)paw_read(dev, REMAPPR_PAW3395_REG_PRODUCT_ID, &data->last_read);
		return;
	}
	const struct gpio_dt_spec *cs = &cfg->bus.config.cs.gpio;

	gpio_pin_set_dt(cs, 0);
	k_busy_wait(1);
	gpio_pin_set_dt(cs, 1);
	k_busy_wait(1);
	gpio_pin_set_dt(cs, 0);
}

/* ---- sequences ------------------------------------------------------------ */

static void paw_load(struct paw_data *data, const struct remappr_paw3395_step *s,
		     size_t len)
{
	data->last_read = 0U;
	data->wait_due = false;
	remappr_paw3395_seq_start(&data->seq, s, len);
	remappr_paw3395_seq_vars(&data->seq, data->vars);
}

/* How early a precise wait wakes: a relative timeout ends up to two ticks
 * past what it asked for. */
static uint32_t paw_wake_margin_us(void)
{
	return 2U * k_ticks_to_us_ceil32(1);
}

/* A wait the sequence asked for: 0 when it was spun here (short ones), else
 * the microseconds the caller sleeps before running on. A precise wait (the
 * §6.2 poll, 1 ms ±1 %) sleeps all but its last two ticks and spins the rest
 * to its deadline (paw_wait_end), so the poll keeps its pace without spinning
 * a millisecond a read, and the bus lock is free while it sleeps. A tick too
 * coarse to leave anything to sleep spins the whole wait. */
static int paw_wait(struct paw_data *data, const struct remappr_paw3395_act *act)
{
	const uint32_t margin = paw_wake_margin_us();

	if (act->wait_us <= PAW_SPIN_MAX_US || (act->precise && act->wait_us <= margin)) {
		k_busy_wait(act->wait_us);
		return 0;
	}
	if (!act->precise) {
		return (int)act->wait_us;
	}
	data->due_cyc = k_cycle_get_32() + k_us_to_cyc_ceil32(act->wait_us);
	data->wait_due = true;
	return (int)(act->wait_us - margin);
}

/* The spun end of a precise wait, right before the action after it. */
static void paw_wait_end(struct paw_data *data)
{
	if (!data->wait_due) {
		return;
	}
	data->wait_due = false;

	const int32_t left = (int32_t)(data->due_cyc - k_cycle_get_32());

	if (left > 0) {
		k_busy_wait(k_cyc_to_us_ceil32((uint32_t)left));
	}
}

/* Run the loaded sequence: 0 when it is through, > 0 the microseconds to wait
 * before calling again, < 0 a bus error. */
static int paw_run(const struct device *dev)
{
	struct paw_data *data = dev->data;
	struct remappr_paw3395_act act;

	paw_wait_end(data);
	for (;;) {
		int err = 0;

		remappr_paw3395_seq_next(&data->seq, data->last_read, &act);
		if (act.kind == REMAPPR_PAW3395_ACT_DONE) {
			return 0;
		}
		if (act.kind == REMAPPR_PAW3395_ACT_WAIT) {
			int r = paw_wait(data, &act);

			if (r > 0) {
				return r;
			}
			continue;
		}
		if (act.kind == REMAPPR_PAW3395_ACT_READ) {
			err = paw_read(dev, act.reg, &data->last_read);
		} else {
			err = paw_write(dev, act.reg, act.val);
		}
		if (err != 0) {
			return err;
		}
	}
}

/* Load and run to the end in the caller's thread, sleeping long waits. */
static int paw_exec(const struct device *dev, const struct remappr_paw3395_step *s,
		    size_t len)
{
	struct paw_data *data = dev->data;
	int r;

	paw_load(data, s, len);
	while ((r = paw_run(dev)) > 0) {
		k_usleep(r);
	}
	return r;
}

static int paw_exec_id(const struct device *dev, enum remappr_paw3395_seq_id id)
{
	size_t len;
	const struct remappr_paw3395_step *t = remappr_paw3395_seq_table(id, &len);

	return paw_exec(dev, t, len);
}

/* The calibrated lift's VarA..VarC come from the settings. */
static void paw_cal_vars(struct paw_data *data)
{
	data->vars[REMAPPR_PAW3395_VAR_A] = data->cfg.cal.a;
	data->vars[REMAPPR_PAW3395_VAR_B] = data->cfg.cal.b;
	data->vars[REMAPPR_PAW3395_VAR_C] = data->cfg.cal.c;
}

/* A setting changed: write its part when the sensor runs; otherwise the
 * power-up setup will. Lock held. */
static int paw_apply(const struct device *dev, remappr_paw3395_build_fn build)
{
	struct paw_data *data = dev->data;

	if (atomic_get(&data->stage) != PAW_RUNNING) {
		return 0;
	}
	size_t n = build(&data->cfg, data->steps, ARRAY_SIZE(data->steps));

	paw_cal_vars(data);
	return paw_exec(dev, data->steps, n);
}

/* ---- locking ------------------------------------------------------------- */

static int paw_hold(const struct device *dev)
{
	struct paw_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	k_mutex_lock(&data->lock, K_FOREVER);
	return 0;
}

/* As paw_hold, refused while a lift calibration runs. */
static int paw_lock(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int err = paw_hold(dev);

	if (err == 0 && data->calibrating) {
		k_mutex_unlock(&data->lock);
		return -EBUSY;
	}
	return err;
}

/* As paw_lock, and the sensor must run. */
static int paw_lock_running(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err == 0 && atomic_get(&data->stage) != PAW_RUNNING) {
		k_mutex_unlock(&data->lock);
		return -EAGAIN;
	}
	return err;
}

static int paw_unlock(const struct device *dev, int ret)
{
	struct paw_data *data = dev->data;

	k_mutex_unlock(&data->lock);
	return ret;
}

/* ---- motion --------------------------------------------------------------- */

static int64_t paw_now_us(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

BUILD_ASSERT(IS_ENABLED(CONFIG_TIMEOUT_64BIT),
	     "PAW3395 motion reads keep absolute deadlines: CONFIG_TIMEOUT_64BIT=y");

/* When the next read is due: one period after the last read's slot, as an
 * absolute deadline. Reads run start to start, so the read's own time, tick
 * rounding and the extra tick of a relative timeout never add to the period
 * (paced from the end of a read, 1000 us came out near 1200 us: 833 Hz). */
static k_timeout_t paw_until_due(struct paw_data *data)
{
	const int64_t due = data->last_burst_us + (int64_t)atomic_get(&data->period_us);

	return due <= paw_now_us() ? K_NO_WAIT : K_TIMEOUT_ABS_US(due);
}

/* The slot a read fills: the one it was due in while it runs within a period
 * of it; else (a line that was quiet, a read off the timeline) a fresh
 * timeline from now, so motion after a pause never catches up missed slots. */
static int64_t paw_slot_us(const struct paw_data *data)
{
	const int64_t now = paw_now_us();
	const int64_t period = (int64_t)atomic_get(&data->period_us);
	const int64_t due = data->last_burst_us + period;

	return (now >= due && now - due < period) ? due : now;
}

static int paw_arm(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;

	return gpio_pin_interrupt_configure_dt(&cfg->motion, GPIO_INT_LEVEL_ACTIVE);
}

static void paw_disarm(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;

	gpio_pin_interrupt_configure_dt(&cfg->motion, GPIO_INT_DISABLE);
}

/* After a read: still held, read again one period on (re-arming a level
 * interrupt on an active line may not fire); else wait for the line. */
static void paw_rearm(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;
	struct paw_data *data = dev->data;

	if (gpio_pin_get_dt(&cfg->motion) > 0) {
		paw_reschedule(&data->motion_work, paw_until_due(data));
		return;
	}
	int r = paw_arm(dev);

	if (r < 0) {
		/* No interrupt: poll at the report period rather than go deaf. */
		LOG_WRN("%s: motion IRQ re-arm failed (%d); polling", dev->name, r);
		paw_reschedule(&data->motion_work, paw_until_due(data));
	}
}

/* §8.2 Motion register procedure, shaped as a burst: Motion (which freezes
 * the deltas), the deltas in order when MOT is set, then the frame readings
 * with Shutter_Upper before Shutter_Lower. */
static int paw_read_registers(const struct device *dev,
			      uint8_t buf[REMAPPR_PAW3395_BURST_LEN])
{
	static const struct {
		uint8_t reg;
		uint8_t at; /* burst byte */
	} after_motion[] = {
		{REMAPPR_PAW3395_REG_DELTA_X_L, 2}, {REMAPPR_PAW3395_REG_DELTA_X_H, 3},
		{REMAPPR_PAW3395_REG_DELTA_Y_L, 4}, {REMAPPR_PAW3395_REG_DELTA_Y_H, 5},
		{REMAPPR_PAW3395_REG_SQUAL, 6}, {REMAPPR_PAW3395_REG_RAWDATA_SUM, 7},
		{REMAPPR_PAW3395_REG_MAXIMUM_RAWDATA, 8},
		{REMAPPR_PAW3395_REG_MINIMUM_RAWDATA, 9},
		{REMAPPR_PAW3395_REG_SHUTTER_UPPER, 10},
		{REMAPPR_PAW3395_REG_SHUTTER_LOWER, 11},
	};
	int err = paw_read(dev, REMAPPR_PAW3395_REG_MOTION, &buf[0]);
	const size_t first = (buf[0] & REMAPPR_PAW3395_MOTION_MOT) != 0U ? 0U : 4U;

	for (size_t i = first; err == 0 && i < ARRAY_SIZE(after_motion); i++) {
		err = paw_read(dev, after_motion[i].reg, &buf[after_motion[i].at]);
	}
	return err;
}

static bool paw_reportable(const struct remappr_paw3395_motion *m)
{
	return m->moved && !m->lifted && (m->dx != 0 || m->dy != 0);
}

/* §7.5.1.1: count the burst; at 3000, settle the result. */
static void paw_aid_feed(const struct device *dev,
			 const struct remappr_paw3395_motion *m)
{
	struct paw_data *data = dev->data;

	if (data->aid_state != PAW_AID_COUNTING) {
		return;
	}
	remappr_paw3395_aid_add(&data->aid, m);
	if (!remappr_paw3395_aid_ready(&data->aid)) {
		return;
	}
	const bool unique = remappr_paw3395_aid_apply(&data->aid, &data->aid_cal);

	data->aid_state = PAW_AID_DONE;
	LOG_INF("%s: aided lift calibration done%s", dev->name,
		unique ? ": unique surface" : "");
}

/* One motion read, decoded and counted. Lock held. */
static int paw_read_motion(const struct device *dev,
			   struct remappr_paw3395_motion *m)
{
	struct paw_data *data = dev->data;
	uint8_t buf[REMAPPR_PAW3395_BURST_LEN_SQUAL2] = {0};
	const bool aid = data->aid_state == PAW_AID_COUNTING;
	const size_t len = aid ? REMAPPR_PAW3395_BURST_LEN_SQUAL2 : REMAPPR_PAW3395_BURST_LEN;

	data->last_burst_us = paw_slot_us(data);
	int err = (IS_ENABLED(CONFIG_REMAPPR_PAW3395_MOTION_REGISTERS) && !aid)
			  ? paw_read_registers(dev, buf)
			  : paw_burst(dev, buf, len);

	if (err != 0) {
		data->stats.errors++;
		return err;
	}
	remappr_paw3395_decode(buf, len, m);
	data->stats.last = *m;
	data->stats.samples++;
	data->stats.reports += paw_reportable(m);
	data->stats.lifted += m->moved && m->lifted;
	paw_aid_feed(dev, m);
	return 0;
}

static void paw_report(const struct device *dev, const struct remappr_paw3395_motion *m)
{
	const struct paw_config *cfg = dev->config;

	if (!paw_reportable(m)) {
		return;
	}
	input_report_rel(dev, cfg->axis_x, m->dx, false, K_FOREVER);
	input_report_rel(dev, cfg->axis_y, m->dy, true, K_FOREVER);
}

static void paw_motion_isr(const struct device *port, struct gpio_callback *cb,
			   uint32_t pins)
{
	struct paw_data *data = CONTAINER_OF(cb, struct paw_data, motion_cb);

	ARG_UNUSED(port);
	ARG_UNUSED(pins);
	paw_disarm(data->dev);
	paw_reschedule(&data->motion_work, paw_until_due(data));
}

static void paw_motion_work(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct paw_data *data = CONTAINER_OF(dwork, struct paw_data, motion_work);
	const struct device *dev = data->dev;
	struct remappr_paw3395_motion m;

	if (k_mutex_lock(&data->lock, K_NO_WAIT) != 0) {
		paw_reschedule(&data->motion_work, K_USEC(PAW_BUSY_RETRY_US));
		return;
	}
	/* Shut down or calibrating: the line stays masked until that ends. */
	if (atomic_get(&data->stage) != PAW_RUNNING || data->calibrating) {
		k_mutex_unlock(&data->lock);
		return;
	}
	int err = paw_read_motion(dev, &m);

	paw_rearm(dev);
	k_mutex_unlock(&data->lock);
	if (err != 0) {
		LOG_WRN("%s: motion read (%d)", dev->name, err);
		return;
	}
	paw_report(dev, &m);
}

/* ---- power-up stages ------------------------------------------------------ */

static void paw_stage(struct paw_data *data, enum paw_stage next, k_timeout_t in)
{
	atomic_set(&data->stage, next);
	paw_reschedule(&data->init_work, in);
}

static void paw_fail(const struct device *dev, const char *what, int err)
{
	struct paw_data *data = dev->data;

	LOG_ERR("%s: %s (%d)", dev->name, what, err);
	atomic_set(&data->stage, PAW_FAILED);
}

/* §6.1 steps 3-5. */
static void st_reset(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;
	struct paw_data *data = dev->data;
	int err = 0;

	paw_ncs_reset(dev);
	if (cfg->reset.port != NULL) {
		gpio_pin_set_dt(&cfg->reset, 1);
		k_busy_wait(1); /* >= 100 ns (§6.3) */
		gpio_pin_set_dt(&cfg->reset, 0);
	} else {
		err = paw_write(dev, REMAPPR_PAW3395_REG_POWER_UP_RESET,
				REMAPPR_PAW3395_POWER_UP_RESET_KEY);
	}
	if (err != 0) {
		paw_fail(dev, "reset", err);
		return;
	}
	paw_stage(data, PAW_CHECK_ID, K_MSEC(REMAPPR_PAW3395_RESET_MS));
}

static void st_check_id(const struct device *dev)
{
	struct paw_data *data = dev->data;
	uint8_t inv = 0U;
	int err = paw_read(dev, REMAPPR_PAW3395_REG_PRODUCT_ID, &data->product_id);

	if (err == 0) {
		err = paw_read(dev, REMAPPR_PAW3395_REG_INV_PRODUCT_ID, &inv);
	}
	if (err == 0) {
		err = paw_read(dev, REMAPPR_PAW3395_REG_REVISION_ID, &data->revision_id);
	}
	if (err == 0 && data->product_id == REMAPPR_PAW3395_PRODUCT_ID &&
	    inv == REMAPPR_PAW3395_INV_PRODUCT_ID) {
		paw_load(data, remappr_paw3395_power_up, remappr_paw3395_power_up_len);
		paw_stage(data, PAW_POWER_UP, K_NO_WAIT);
		return;
	}
	LOG_WRN("%s: product id 0x%02x / 0x%02x, want 0x%02x / 0x%02x", dev->name,
		data->product_id, inv, REMAPPR_PAW3395_PRODUCT_ID,
		REMAPPR_PAW3395_INV_PRODUCT_ID);
	if (++data->id_tries >= PAW_ID_TRIES) {
		paw_fail(dev, "not a PAW3395", -ENODEV);
		return;
	}
	paw_stage(data, PAW_RESET, K_MSEC(PAW_RETRY_MS));
}

static void st_power_up(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int r = paw_run(dev);

	if (r > 0) {
		paw_reschedule(&data->init_work, K_USEC(r));
		return;
	}
	if (r < 0) {
		paw_fail(dev, "power-up setting", r);
		return;
	}
	if (remappr_paw3395_seq_timed_out(&data->seq)) {
		LOG_WRN("%s: 0x6C never read 0x80; datasheet fallback applied", dev->name);
	}
	size_t n = remappr_paw3395_setup_steps(&data->cfg, data->steps,
					       ARRAY_SIZE(data->steps));

	if (n == 0U) {
		paw_fail(dev, "setup steps", -EINVAL);
		return;
	}
	paw_load(data, data->steps, n);
	paw_cal_vars(data);
	paw_stage(data, PAW_SETUP, K_NO_WAIT);
}

static void paw_start_periodic(struct paw_data *data)
{
	if (CONFIG_REMAPPR_PAW3395_HEALTH_S > 0) {
		data->health_armed = false;
		paw_schedule(&data->health_work, K_SECONDS(CONFIG_REMAPPR_PAW3395_HEALTH_S));
	}
	if (CONFIG_REMAPPR_PAW3395_DIAG_MS > 0) {
		paw_schedule(&data->diag_work, K_MSEC(CONFIG_REMAPPR_PAW3395_DIAG_MS));
	}
}

static void st_setup(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int r = paw_run(dev);

	if (r > 0) {
		paw_reschedule(&data->init_work, K_USEC(r));
		return;
	}
	if (r < 0) {
		paw_fail(dev, "setup", r);
		return;
	}
	atomic_set(&data->stage, PAW_RUNNING);
	data->stats.resets += data->booted;
	data->booted = true;
	LOG_INF("%s: tracking (product 0x%02x, revision 0x%02x)", dev->name,
		data->product_id, data->revision_id);
	r = paw_arm(dev);
	if (r < 0) {
		paw_fail(dev, "motion IRQ", r);
		return;
	}
	paw_start_periodic(data);
}

typedef void (*paw_stage_fn)(const struct device *dev);

static const paw_stage_fn paw_stages[] = {
	[PAW_RESET] = st_reset,
	[PAW_CHECK_ID] = st_check_id,
	[PAW_POWER_UP] = st_power_up,
	[PAW_SETUP] = st_setup,
};

static void paw_init_work(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct paw_data *data = CONTAINER_OF(dwork, struct paw_data, init_work);
	const atomic_val_t stage = atomic_get(&data->stage);

	if (stage < 0 || stage >= (atomic_val_t)ARRAY_SIZE(paw_stages) ||
	    paw_stages[stage] == NULL) {
		return;
	}
	k_mutex_lock(&data->lock, K_FOREVER);
	paw_stages[stage](data->dev);
	k_mutex_unlock(&data->lock);
}

/* From step 3 of the power-up again (a failed health check). Lock held. */
static void paw_recover(const struct device *dev)
{
	struct paw_data *data = dev->data;

	paw_disarm(dev);
	data->id_tries = 0U;
	paw_stage(data, PAW_RESET, K_NO_WAIT);
}

/* ---- periodic: Chip_Observation, diagnostics ----------------------------- */

/* §8.2: clear Chip_Observation, come back after Tdly_obs, read it; anything
 * but 0xB7 / 0xBF (an ESD or EFT/B upset) reloads the sensor. */
static void paw_health_work(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct paw_data *data = CONTAINER_OF(dwork, struct paw_data, health_work);
	const struct device *dev = data->dev;
	uint8_t val = 0U;
	int err;

	k_mutex_lock(&data->lock, K_FOREVER);
	if (atomic_get(&data->stage) != PAW_RUNNING || data->calibrating) {
		k_mutex_unlock(&data->lock);
		paw_reschedule(dwork, K_SECONDS(CONFIG_REMAPPR_PAW3395_HEALTH_S));
		return;
	}
	if (!data->health_armed) {
		err = paw_write(dev, REMAPPR_PAW3395_REG_OBSERVATION, 0x00U);
		err = err != 0 ? err : paw_read(dev, REMAPPR_PAW3395_REG_REST3_PERIOD, &val);
		data->health_armed = err == 0;
		k_mutex_unlock(&data->lock);
		paw_reschedule(dwork, K_MSEC(remappr_paw3395_obs_delay_ms(val)));
		return;
	}
	data->health_armed = false;
	err = paw_read(dev, REMAPPR_PAW3395_REG_OBSERVATION, &val);
	if (err == 0 && !remappr_paw3395_observation_ok(val)) {
		LOG_WRN("%s: chip observation 0x%02x; reloading the sensor", dev->name, val);
		paw_recover(dev);
	}
	k_mutex_unlock(&data->lock);
	paw_reschedule(dwork, K_SECONDS(CONFIG_REMAPPR_PAW3395_HEALTH_S));
}

static const char *const paw_op_modes[] = {"run", "rest1", "rest2", "rest3"};

static void paw_diag_work(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct paw_data *data = CONTAINER_OF(dwork, struct paw_data, diag_work);
	struct remappr_paw3395_motion m;

	if (remappr_paw3395_sample(data->dev, &m) == 0) {
		LOG_INF("%s: %s%s%s obs 0x%02x squal %u (%u features) rawdata sum %u "
			"(avg %u) max %u min %u shutter %u dx %d dy %d",
			data->dev->name, paw_op_modes[m.op_mode & 3U],
			m.moved ? " moved" : "", m.lifted ? " lifted" : "", m.observation,
			m.squal, remappr_paw3395_features(m.squal), m.rawdata_sum,
			remappr_paw3395_avg_rawdata(m.rawdata_sum), m.rawdata_max,
			m.rawdata_min, m.shutter, m.dx, m.dy);
	}
	paw_reschedule(dwork, K_MSEC(CONFIG_REMAPPR_PAW3395_DIAG_MS));
}

/* ---- API: state ------------------------------------------------------------ */

bool remappr_paw3395_is_running(const struct device *dev)
{
	struct paw_data *data = dev->data;

	return device_is_ready(dev) && atomic_get(&data->stage) == PAW_RUNNING;
}

int remappr_paw3395_get_config(const struct device *dev,
			       struct remappr_paw3395_cfg *out)
{
	struct paw_data *data = dev->data;
	int err = paw_hold(dev);

	if (err == 0) {
		*out = data->cfg;
	}
	return err != 0 ? err : paw_unlock(dev, 0);
}

int remappr_paw3395_get_ids(const struct device *dev, uint8_t *product,
			    uint8_t *revision)
{
	struct paw_data *data = dev->data;
	int err = paw_hold(dev);

	if (err == 0) {
		*product = data->product_id;
		*revision = data->revision_id;
	}
	return err != 0 ? err : paw_unlock(dev, 0);
}

int remappr_paw3395_get_stats(const struct device *dev,
			      struct remappr_paw3395_stats *out)
{
	struct paw_data *data = dev->data;
	int err = paw_hold(dev);

	if (err == 0) {
		*out = data->stats;
	}
	return err != 0 ? err : paw_unlock(dev, 0);
}

/* ---- API: settings ------------------------------------------------------------- */

int remappr_paw3395_set_cpi_xy(const struct device *dev, uint32_t cpi_x,
			       uint32_t cpi_y)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.cpi_x = remappr_paw3395_cpi_clamp(cpi_x);
	data->cfg.cpi_y = remappr_paw3395_cpi_clamp(cpi_y);
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_cpi_steps));
}

int remappr_paw3395_set_cpi(const struct device *dev, uint32_t cpi)
{
	return remappr_paw3395_set_cpi_xy(dev, cpi, cpi);
}

int remappr_paw3395_set_mode(const struct device *dev, enum remappr_paw3395_mode mode)
{
	struct paw_data *data = dev->data;

	if ((unsigned int)mode >= REMAPPR_PAW3395_MODE_COUNT) {
		return -EINVAL;
	}
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.mode = (uint8_t)mode;
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_config_steps));
}

int remappr_paw3395_set_lift(const struct device *dev, enum remappr_paw3395_lift lift,
			     const struct remappr_paw3395_lift_cal *cal)
{
	struct paw_data *data = dev->data;
	const bool calibrated = lift == REMAPPR_PAW3395_LIFT_CALIBRATED;

	if ((unsigned int)lift >= REMAPPR_PAW3395_LIFT_COUNT || (calibrated && cal == NULL)) {
		return -EINVAL;
	}
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.lift = (uint8_t)lift;
	data->cfg.cal = calibrated ? *cal : data->cfg.cal;
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_lift_change_steps));
}

int remappr_paw3395_set_angle_snap(const struct device *dev, bool on)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.angle_snap = on;
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_snap_steps));
}

int remappr_paw3395_set_angle_tune(const struct device *dev, int8_t degrees)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.angle_tune = (int8_t)CLAMP(degrees, -REMAPPR_PAW3395_ANGLE_TUNE_MAX,
					     REMAPPR_PAW3395_ANGLE_TUNE_MAX);
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_angle_tune_steps));
}

int remappr_paw3395_set_axis(const struct device *dev, bool swap_xy, bool invert_x,
			     bool invert_y)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.swap_xy = swap_xy;
	data->cfg.invert_x = invert_x;
	data->cfg.invert_y = invert_y;
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_axis_steps));
}

int remappr_paw3395_set_awake(const struct device *dev, bool awake)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	data->cfg.force_awake = awake;
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_awake_steps));
}

/* The power service calls this on every level change, and active and idle
 * both mean "no hold": only a real change (into or out of sleep) touches the
 * sensor. cfg.rest_hold is what the sensor runs with, or gets at power-up; a
 * write that fails puts the old value back so the next call tries again. */
int remappr_paw3395_set_rest_hold(const struct device *dev, bool hold)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	if (data->cfg.rest_hold == hold) {
		return paw_unlock(dev, 0);
	}
	data->cfg.rest_hold = hold;
	err = paw_apply(dev, remappr_paw3395_awake_steps);
	if (err != 0) {
		data->cfg.rest_hold = !hold;
	}
	return paw_unlock(dev, err);
}

static void paw_patch(uint32_t *field, uint32_t val)
{
	*field = val != 0U ? val : *field;
}

int remappr_paw3395_set_rest(const struct device *dev,
			     const struct remappr_paw3395_rest *rest)
{
	struct paw_data *data = dev->data;
	struct remappr_paw3395_rest *r = &data->cfg.rest;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	paw_patch(&r->run_downshift_ms, rest->run_downshift_ms);
	paw_patch(&r->rest1_period_ms, rest->rest1_period_ms);
	paw_patch(&r->rest1_downshift_ms, rest->rest1_downshift_ms);
	paw_patch(&r->rest2_period_ms, rest->rest2_period_ms);
	paw_patch(&r->rest2_downshift_ms, rest->rest2_downshift_ms);
	paw_patch(&r->rest3_period_ms, rest->rest3_period_ms);
	return paw_unlock(dev, paw_apply(dev, remappr_paw3395_rest_steps));
}

int remappr_paw3395_get_rest(const struct device *dev, struct remappr_paw3395_rest *out)
{
	uint8_t regs[REMAPPR_PAW3395_REST_REGS];
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	for (uint8_t i = 0U; err == 0 && i < REMAPPR_PAW3395_REST_REGS; i++) {
		err = paw_read(dev, REMAPPR_PAW3395_REG_RUN_DOWNSHIFT + i, &regs[i]);
	}
	if (err == 0) {
		remappr_paw3395_rest_decode(regs, out);
	}
	return paw_unlock(dev, err);
}

int remappr_paw3395_set_period_us(const struct device *dev, uint32_t period_us)
{
	struct paw_data *data = dev->data;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	if (period_us == 0U) {
		period_us = CONFIG_REMAPPR_PAW3395_INPUT_PERIOD_US;
	}
	atomic_set(&data->period_us, MAX(period_us, PAW_PERIOD_MIN_US));
	return 0;
}

/* ---- API: procedures ------------------------------------------------------------ */

int remappr_paw3395_sample(const struct device *dev, struct remappr_paw3395_motion *out)
{
	struct remappr_paw3395_motion m;
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	err = paw_unlock(dev, paw_read_motion(dev, &m));
	if (err == 0) {
		paw_report(dev, &m);
		*out = m;
	}
	return err;
}

int remappr_paw3395_observe(const struct device *dev, uint8_t *val)
{
	uint8_t rest3 = 0U;
	uint8_t obs = 0U;
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	err = paw_write(dev, REMAPPR_PAW3395_REG_OBSERVATION, 0x00U);
	err = err != 0 ? err : paw_read(dev, REMAPPR_PAW3395_REG_REST3_PERIOD, &rest3);
	if (paw_unlock(dev, err) != 0) {
		return err;
	}
	k_msleep(remappr_paw3395_obs_delay_ms(rest3));
	err = paw_lock_running(dev);
	if (err != 0) {
		return err;
	}
	err = paw_unlock(dev, paw_read(dev, REMAPPR_PAW3395_REG_OBSERVATION, &obs));
	if (val != NULL) {
		*val = obs;
	}
	if (err != 0) {
		return err;
	}
	return remappr_paw3395_observation_ok(obs) ? 0 : -EIO;
}

int remappr_paw3395_prepare_off(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;
	struct paw_data *data = dev->data;
	struct remappr_paw3395_motion m;
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	(void)k_work_cancel_delayable(&data->motion_work);
	/* Read what is pending so MOTION lets go; still held = it is moving. */
	err = paw_read_motion(dev, &m);
	if (err == 0 && gpio_pin_get_dt(&cfg->motion) > 0) {
		err = -EBUSY;
	}
	if (err != 0) {
		paw_rearm(dev);
		return paw_unlock(dev, err);
	}
	/* Stays in the rest modes in force; the power service arms MOTION with
	 * the chip's wake backend right before the off. */
	paw_disarm(dev);
	return paw_unlock(dev, 0);
}

void remappr_paw3395_cancel_off(const struct device *dev)
{
	if (paw_lock_running(dev) != 0) {
		return;
	}
	paw_rearm(dev);
	(void)paw_unlock(dev, 0);
}

const struct gpio_dt_spec *remappr_paw3395_motion_pin(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;

	return &cfg->motion;
}

int remappr_paw3395_shutdown(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	paw_disarm(dev);
	(void)k_work_cancel_delayable(&data->motion_work);
	atomic_set(&data->stage, PAW_SHUTDOWN);
	LOG_INF("%s: shutdown", dev->name);
	return paw_unlock(dev, paw_exec_id(dev, REMAPPR_PAW3395_SEQ_SHUTDOWN));
}

int remappr_paw3395_wake(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int err = paw_lock(dev);

	if (err != 0) {
		return err;
	}
	if (atomic_get(&data->stage) != PAW_SHUTDOWN) {
		return paw_unlock(dev, -EALREADY);
	}
	/* §7.2: the power-up sequence from step 2 (supplies are up: wait, then
	 * NCS, reset, the setting, the board's setup). */
	data->id_tries = 0U;
	paw_stage(data, PAW_RESET, K_MSEC(REMAPPR_PAW3395_SUPPLY_MS));
	return paw_unlock(dev, 0);
}

/* §7.1 steps 10-11 for every pixel after the first. Lock held. */
static int paw_grab_pixels(const struct device *dev, uint8_t *px)
{
	struct paw_data *data = dev->data;
	int err = 0;

	for (size_t i = 1U; err == 0 && i < REMAPPR_PAW3395_FRAME_PIXELS; i++) {
		err = paw_exec_id(dev, REMAPPR_PAW3395_SEQ_GRAB_PIXEL);
		err = (err == 0 && remappr_paw3395_seq_timed_out(&data->seq)) ? -ETIMEDOUT
									     : err;
		px[i] = data->last_read & REMAPPR_PAW3395_RAWDATA_MASK;
	}
	return err;
}

int remappr_paw3395_grab_frame(const struct device *dev,
			       uint8_t px[REMAPPR_PAW3395_FRAME_PIXELS])
{
	struct paw_data *data = dev->data;
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	paw_disarm(dev);
	err = paw_exec_id(dev, REMAPPR_PAW3395_SEQ_GRAB_BEGIN);
	err = (err == 0 && remappr_paw3395_seq_timed_out(&data->seq)) ? -ETIMEDOUT : err;
	px[0] = data->last_read & REMAPPR_PAW3395_RAWDATA_MASK;
	err = err != 0 ? err : paw_grab_pixels(dev, px);

	const int end = paw_exec_id(dev, REMAPPR_PAW3395_SEQ_GRAB_END);

	paw_rearm(dev);
	return paw_unlock(dev, err != 0 ? err : end);
}

int remappr_paw3395_lift_cal_start(const struct device *dev)
{
	struct paw_data *data = dev->data;
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	paw_disarm(dev);
	err = paw_exec_id(dev, REMAPPR_PAW3395_SEQ_LIFT_CAL_START);
	if (err != 0) {
		/* Back to bank 0 and the saved mode; motion again. */
		(void)paw_exec_id(dev, REMAPPR_PAW3395_SEQ_LIFT_CAL_FAILED);
		paw_rearm(dev);
		return paw_unlock(dev, err);
	}
	data->calibrating = true;
	LOG_INF("%s: lift calibration: move over the whole surface, then stop", dev->name);
	return paw_unlock(dev, 0);
}

/* After a calibration: the lift in force again (a pass or a fail leaves the
 * universal 1 mm), the motion summed meanwhile dropped (§8.2: writing Motion
 * clears it), motion on. Lock held. */
static int paw_cal_finish(const struct device *dev)
{
	struct paw_data *data = dev->data;
	size_t n = remappr_paw3395_lift_change_steps(&data->cfg, data->steps,
						     ARRAY_SIZE(data->steps));

	paw_cal_vars(data);
	int err = paw_exec(dev, data->steps, n);

	data->calibrating = false;
	err = err != 0 ? err : paw_write(dev, REMAPPR_PAW3395_REG_MOTION, 0x00U);
	paw_rearm(dev);
	return err;
}

int remappr_paw3395_lift_cal_stop(const struct device *dev,
				  struct remappr_paw3395_lift_cal *out)
{
	struct paw_data *data = dev->data;
	int err = paw_hold(dev);

	if (err != 0) {
		return err;
	}
	if (!data->calibrating) {
		return paw_unlock(dev, -EALREADY);
	}
	err = paw_exec_id(dev, REMAPPR_PAW3395_SEQ_LIFT_CAL_STOP);
	const bool passed = err == 0 && !remappr_paw3395_seq_timed_out(&data->seq);
	const int result = paw_exec_id(dev, passed ? REMAPPR_PAW3395_SEQ_LIFT_CAL_PASSED
						   : REMAPPR_PAW3395_SEQ_LIFT_CAL_FAILED);

	if (passed && result == 0 && out != NULL) {
		*out = (struct remappr_paw3395_lift_cal){
			.a = data->vars[REMAPPR_PAW3395_VAR_A],
			.b = data->vars[REMAPPR_PAW3395_VAR_B],
			.c = data->vars[REMAPPR_PAW3395_VAR_C],
		};
	}
	const int finish = paw_cal_finish(dev);

	LOG_INF("%s: lift calibration %s", dev->name, passed ? "passed" : "failed");
	err = err != 0 ? err : (result != 0 ? result : finish);
	return paw_unlock(dev, err != 0 ? err : (passed ? 0 : -EAGAIN));
}

int remappr_paw3395_lift_cal_aid(const struct device *dev,
				 const struct remappr_paw3395_lift_cal *cal)
{
	struct paw_data *data = dev->data;

	if (cal == NULL) {
		return -EINVAL;
	}
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	data->aid = (struct remappr_paw3395_aid){0};
	data->aid_cal = *cal;
	data->aid_state = PAW_AID_COUNTING;
	return paw_unlock(dev, 0);
}

int remappr_paw3395_lift_cal_aid_result(const struct device *dev,
					struct remappr_paw3395_lift_cal *out,
					uint32_t *samples)
{
	static const int by_state[] = {
		[PAW_AID_NONE] = -ENODATA,
		[PAW_AID_COUNTING] = -EBUSY,
		[PAW_AID_DONE] = 0,
	};
	struct paw_data *data = dev->data;
	int err = paw_hold(dev);

	if (err != 0) {
		return err;
	}
	if (samples != NULL) {
		*samples = data->aid.samples;
	}
	err = by_state[data->aid_state];
	if (err == 0 && out != NULL) {
		*out = data->aid_cal;
	}
	return paw_unlock(dev, err);
}

/* A banked address selects its bank around the access (§8.1 note 2). */
static int paw_bank_enter(const struct device *dev, uint16_t addr)
{
	const uint8_t bank = (uint8_t)(addr >> 8);

	return bank != 0U ? paw_write(dev, REMAPPR_PAW3395_REG_BANK, bank) : 0;
}

static int paw_bank_leave(const struct device *dev, uint16_t addr, int err)
{
	if ((addr >> 8) == 0U) {
		return err;
	}
	int back = paw_write(dev, REMAPPR_PAW3395_REG_BANK, 0x00U);

	return err != 0 ? err : back;
}

int remappr_paw3395_reg_read(const struct device *dev, uint16_t addr, uint8_t *val)
{
	const uint8_t reg = (uint8_t)(addr & 0xFFU);

	if (reg > REMAPPR_PAW3395_REG_MAX) {
		return -EINVAL;
	}
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	err = paw_bank_enter(dev, addr);
	err = err != 0 ? err : paw_read(dev, reg, val);
	return paw_unlock(dev, paw_bank_leave(dev, addr, err));
}

int remappr_paw3395_reg_write(const struct device *dev, uint16_t addr, uint8_t val)
{
	const uint8_t reg = (uint8_t)(addr & 0xFFU);

	if (reg > REMAPPR_PAW3395_REG_MAX || reg == REMAPPR_PAW3395_REG_BANK) {
		return -EINVAL;
	}
	int err = paw_lock_running(dev);

	if (err != 0) {
		return err;
	}
	err = paw_bank_enter(dev, addr);
	err = err != 0 ? err : paw_write(dev, reg, val);
	return paw_unlock(dev, paw_bank_leave(dev, addr, err));
}

/* ---- init ----------------------------------------------------------------- */

static int paw_init(const struct device *dev)
{
	const struct paw_config *cfg = dev->config;
	struct paw_data *data = dev->data;
	int err;

	if (!spi_is_ready_dt(&cfg->bus) || !gpio_is_ready_dt(&cfg->motion)) {
		return -ENODEV;
	}
	if (cfg->reset.port != NULL && !gpio_is_ready_dt(&cfg->reset)) {
		return -ENODEV;
	}
	data->dev = dev;
	data->cfg = cfg->setup;
	data->cfg.cpi_x = remappr_paw3395_cpi_clamp(data->cfg.cpi_x);
	data->cfg.cpi_y = remappr_paw3395_cpi_clamp(data->cfg.cpi_y);
	k_mutex_init(&data->lock);
	paw_wq_start();
	atomic_set(&data->period_us, CONFIG_REMAPPR_PAW3395_INPUT_PERIOD_US);
	k_work_init_delayable(&data->init_work, paw_init_work);
	k_work_init_delayable(&data->motion_work, paw_motion_work);
	k_work_init_delayable(&data->health_work, paw_health_work);
	k_work_init_delayable(&data->diag_work, paw_diag_work);

	err = gpio_pin_configure_dt(&cfg->motion, GPIO_INPUT);
	if (err == 0 && cfg->reset.port != NULL) {
		err = gpio_pin_configure_dt(&cfg->reset, GPIO_OUTPUT_INACTIVE);
	}
	if (err != 0) {
		return err;
	}
	gpio_init_callback(&data->motion_cb, paw_motion_isr, BIT(cfg->motion.pin));
	err = gpio_add_callback_dt(&cfg->motion, &data->motion_cb);
	if (err != 0) {
		return err;
	}
	/* Supplies settle before the reset (§6.1 step 2). */
	paw_stage(data, PAW_RESET, K_MSEC(REMAPPR_PAW3395_SUPPLY_MS));
	return 0;
}

#define PAW_ANGLE_TUNE(n) ((int32_t)DT_INST_PROP(n, angle_tune))

#define PAW_CPI_Y(n)                                                           \
	(DT_INST_PROP(n, res_cpi_y) != 0 ? DT_INST_PROP(n, res_cpi_y)          \
					 : DT_INST_PROP(n, res_cpi))

/* lift-calibration = [VarA VarB VarC] wins over lift-height-2mm. */
#define PAW_LIFT(n)                                                            \
	(DT_INST_NODE_HAS_PROP(n, lift_calibration)                            \
		 ? REMAPPR_PAW3395_LIFT_CALIBRATED                             \
		 : (DT_INST_PROP(n, lift_height_2mm) ? REMAPPR_PAW3395_LIFT_2MM \
						     : REMAPPR_PAW3395_LIFT_1MM))

#define PAW_CAL(n)                                                             \
	COND_CODE_1(DT_INST_NODE_HAS_PROP(n, lift_calibration),                \
		    ({.a = DT_INST_PROP_BY_IDX(n, lift_calibration, 0),        \
		      .b = DT_INST_PROP_BY_IDX(n, lift_calibration, 1),        \
		      .c = DT_INST_PROP_BY_IDX(n, lift_calibration, 2)}),      \
		    ({.a = 0x25, .b = 0x0C, .c = 0x2D}))

#define PAW_DEFINE(n)                                                          \
	BUILD_ASSERT(DT_INST_PROP(n, res_cpi) >= REMAPPR_PAW3395_CPI_MIN &&    \
			     DT_INST_PROP(n, res_cpi) <= REMAPPR_PAW3395_CPI_MAX, \
		     "res-cpi must be 50..26000");                             \
	BUILD_ASSERT(DT_INST_PROP(n, res_cpi_y) <= REMAPPR_PAW3395_CPI_MAX,    \
		     "res-cpi-y must be 0 or 50..26000");                      \
	BUILD_ASSERT(DT_INST_PROP(n, spi_max_frequency) <=                     \
			     REMAPPR_PAW3395_SCLK_MAX_HZ,                      \
		     "PAW3395 SCLK is at most 10 MHz");                        \
	BUILD_ASSERT(PAW_ANGLE_TUNE(n) >= -REMAPPR_PAW3395_ANGLE_TUNE_MAX &&   \
			     PAW_ANGLE_TUNE(n) <= REMAPPR_PAW3395_ANGLE_TUNE_MAX, \
		     "angle-tune must be -30..30");                            \
	static const struct paw_config paw_config_##n = {                      \
		.bus = SPI_DT_SPEC_INST_GET(n, PAW_SPI_OP),                    \
		.motion = GPIO_DT_SPEC_INST_GET(n, motion_gpios),              \
		.reset = GPIO_DT_SPEC_INST_GET_OR(n, reset_gpios, {0}),        \
		.axis_x = DT_INST_PROP(n, zephyr_axis_x),                      \
		.axis_y = DT_INST_PROP(n, zephyr_axis_y),                      \
		.setup = {                                                     \
			.cpi_x = DT_INST_PROP(n, res_cpi),                     \
			.cpi_y = PAW_CPI_Y(n),                                 \
			.mode = DT_INST_ENUM_IDX(n, performance_mode),         \
			.lift = PAW_LIFT(n),                                   \
			.cal = PAW_CAL(n),                                     \
			.angle_snap = DT_INST_PROP(n, angle_snap),             \
			.angle_tune = (int8_t)PAW_ANGLE_TUNE(n),               \
			.swap_xy = DT_INST_PROP(n, swap_xy),                   \
			.invert_x = DT_INST_PROP(n, invert_x),                 \
			.invert_y = DT_INST_PROP(n, invert_y),                 \
			.force_awake = DT_INST_PROP(n, force_awake),           \
			.motion_active_high =                                  \
				!(DT_INST_GPIO_FLAGS(n, motion_gpios) &        \
				  GPIO_ACTIVE_LOW),                            \
			.rest = {                                              \
				.run_downshift_ms = DT_INST_PROP(n, run_downshift_ms), \
				.rest1_period_ms = DT_INST_PROP(n, rest1_period_ms), \
				.rest1_downshift_ms =                          \
					DT_INST_PROP(n, rest1_downshift_ms),   \
				.rest2_period_ms = DT_INST_PROP(n, rest2_period_ms), \
				.rest2_downshift_ms =                          \
					DT_INST_PROP(n, rest2_downshift_ms),   \
				.rest3_period_ms = DT_INST_PROP(n, rest3_period_ms), \
			},                                                     \
		},                                                             \
	};                                                                     \
	static struct paw_data paw_data_##n;                                   \
	DEVICE_DT_INST_DEFINE(n, paw_init, NULL, &paw_data_##n,                \
			      &paw_config_##n, POST_KERNEL,                    \
			      CONFIG_INPUT_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(PAW_DEFINE)
