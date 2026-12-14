/*
 * PAW3395 input driver on native_sim (drivers/input/paw3395/remappr_paw3395.c): a fake
 * sensor, bound to the DT node as a spi-emul emulator, answers the driver
 * from a banked register file. It misreads its product ID once (the driver
 * must retry), sets the 0x6C poll on the third read, serves a staged motion
 * burst (or, in the register-read build, the same bytes as registers 0x02 to
 * 0x0C), and plays the §7 procedures' status registers: Chip_Observation,
 * the RawData grab and the lift calibration. Checks the boot setup, motion
 * events, lift, pacing, every run-time setting and every procedure.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases plus a fake sensor emulator for one driver

#define DT_DRV_COMPAT pixart_paw3395

#include <string.h>

#include <zephyr/ztest.h>
#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>
#include <zephyr/input/input.h>

#include <remappr/paw3395.h>
#include <remappr/paw3395_proto.h>
#if defined(CONFIG_REMAPPR_PAW3395_ADAPTER)
#include <remappr/part_registry.h>
#endif

#define PAW_NODE DT_NODELABEL(paw)

static const struct device *const paw = DEVICE_DT_GET(PAW_NODE);
static const struct gpio_dt_spec motion = GPIO_DT_SPEC_GET(PAW_NODE, motion_gpios);

/* ---- the fake sensor ------------------------------------------------------ */

struct fake {
	uint8_t regs[0x20][0x80]; /* [bank][reg] */
	uint8_t bank;
	int pending;              /* register addressed, awaiting its data */
	unsigned int bad_id_reads;
	unsigned int id_reads;
	unsigned int poll_reads;
	unsigned int poll_hit;
	unsigned int bursts;
	unsigned int shutdowns;
	uint8_t burst[REMAPPR_PAW3395_BURST_LEN_SQUAL2];
	bool release_on_burst;
	uint8_t observation;      /* what 0x15 reads after a clear      */
	uint8_t cal_status;       /* bank 4 0x4C, the calibration's     */
	unsigned int grab_reads;  /* 0x59 reads since the grab started  */
	unsigned int pixels;
	unsigned int xfers;       /* bus transactions, every kind        */
	uint32_t poll_cyc[8];     /* when the first 0x6C reads came      */
	unsigned int poll_stamps;
};

static struct fake fk;
/* The register file as the driver left it at boot. */
static uint8_t boot_regs[0x20][0x80];

/* Bank-0 registers 0x02..0x0C read the staged burst's bytes (§5.7.1 order;
 * 0x0B is Shutter_Lower, burst byte 11). -1: not from the burst. */
static const int8_t burst_byte[0x0D] = {
	-1, -1, 0, 2, 3, 4, 5, 6, 7, 8, 9, 11, 10,
};

static void release_motion(struct fake *f)
{
	if (f->release_on_burst) {
		gpio_emul_input_set(motion.port, motion.pin, 1);
	}
}

static uint8_t fake_read_bank0(struct fake *f, uint8_t reg)
{
	switch (reg) {
	case REMAPPR_PAW3395_REG_PRODUCT_ID:
		f->id_reads++;
		return f->id_reads <= f->bad_id_reads ? 0x00U : REMAPPR_PAW3395_PRODUCT_ID;
	case 0x6CU:
		if (f->poll_stamps < ARRAY_SIZE(f->poll_cyc)) {
			f->poll_cyc[f->poll_stamps++] = k_cycle_get_32();
		}
		f->poll_reads++;
		return f->poll_reads >= f->poll_hit ? 0x80U : 0x00U;
	case REMAPPR_PAW3395_REG_RAWDATA_GRAB_STATUS:
		/* PG_FIRST with the first pixel, then PG_VALID. */
		return f->grab_reads++ == 0U ? 0xC0U : 0x80U;
	case REMAPPR_PAW3395_REG_RAWDATA_GRAB:
		return (uint8_t)(f->pixels++ | 0x80U); /* bit 7 is not pixel */
	default:
		break;
	}
	if (reg < ARRAY_SIZE(burst_byte) && burst_byte[reg] >= 0) {
		if (reg == REMAPPR_PAW3395_REG_DELTA_Y_H) {
			release_motion(f); /* the deltas are read */
		}
		return f->burst[burst_byte[reg]];
	}
	return f->regs[0][reg];
}

static uint8_t fake_read(struct fake *f, uint8_t reg)
{
	if (f->bank == 0x04U && reg == 0x4CU) {
		return f->cal_status;
	}
	if (f->bank == 0x04U && reg == 0x4DU) {
		return 0x33U; /* VarA */
	}
	return f->bank == 0U ? fake_read_bank0(f, reg) : f->regs[f->bank][reg];
}

static void fake_write(struct fake *f, uint8_t reg, uint8_t val)
{
	if (reg == REMAPPR_PAW3395_REG_BANK) {
		f->bank = val & 0x1FU;
		return;
	}
	f->regs[f->bank][reg] = val;
	if (f->bank != 0U) {
		return;
	}
	if (reg == REMAPPR_PAW3395_REG_SHUTDOWN && val == REMAPPR_PAW3395_SHUTDOWN_KEY) {
		f->shutdowns++;
	}
	if (reg == REMAPPR_PAW3395_REG_OBSERVATION) {
		f->regs[0][reg] = f->observation; /* the chip sets it again */
	}
	if (reg == REMAPPR_PAW3395_REG_RAWDATA_GRAB && val == 0xFFU) {
		f->grab_reads = 0U;
		f->pixels = 0U;
	}
}

static void fake_rx(struct fake *f, uint8_t *buf, size_t len)
{
	if (f->pending != REMAPPR_PAW3395_REG_MOTION_BURST) {
		buf[0] = fake_read(f, (uint8_t)f->pending);
		return;
	}
	f->bursts++;
	memcpy(buf, f->burst, MIN(len, sizeof(f->burst)));
	release_motion(f);
}

static int fake_io(const struct emul *target, const struct spi_config *config,
		   const struct spi_buf_set *tx, const struct spi_buf_set *rx)
{
	ARG_UNUSED(target);
	ARG_UNUSED(config);

	fk.xfers++;
	if (tx != NULL && tx->count >= 1 && tx->buffers[0].buf != NULL) {
		const uint8_t *b = tx->buffers[0].buf;

		if ((b[0] & 0x80U) != 0U && tx->buffers[0].len >= 2U) {
			fake_write(&fk, b[0] & 0x7FU, b[1]);
		} else {
			fk.pending = b[0] & 0x7F;
		}
	}
	if (rx != NULL && rx->count >= 1 && rx->buffers[0].buf != NULL) {
		fake_rx(&fk, rx->buffers[0].buf, rx->buffers[0].len);
	}
	return 0;
}

static const struct spi_emul_api fake_api = {.io = fake_io};

static int fake_init(const struct emul *target, const struct device *parent)
{
	ARG_UNUSED(target);
	ARG_UNUSED(parent);
	fk.regs[0][REMAPPR_PAW3395_REG_INV_PRODUCT_ID] = REMAPPR_PAW3395_INV_PRODUCT_ID;
	fk.regs[0][REMAPPR_PAW3395_REG_REVISION_ID] = 0x02U;
	fk.regs[0][REMAPPR_PAW3395_REG_AXIS_CTRL] = 0x60U; /* reset value */
	fk.regs[0][REMAPPR_PAW3395_REG_MOTION_CTRL] = 0x02U;
	fk.bad_id_reads = 1U; /* the first ID check fails */
	fk.poll_hit = 3U;
	fk.pending = -1;
	fk.observation = REMAPPR_PAW3395_OBSERVATION_OK_A;
	fk.cal_status = REMAPPR_PAW3395_LIFT_CAL_PASS;
	return 0;
}

EMUL_DT_INST_DEFINE(0, fake_init, NULL, NULL, &fake_api, NULL);

/* ---- what the driver reports ------------------------------------------------ */

#define EV_MAX 64

static struct {
	uint16_t code[EV_MAX];
	int32_t value[EV_MAX];
	bool sync[EV_MAX];
	atomic_t n;
	k_tid_t thread; /* who reported the last one */
} ev;

static void on_input(struct input_event *e, void *user)
{
	ARG_UNUSED(user);
	atomic_val_t i = atomic_inc(&ev.n);

	ev.thread = k_current_get();
	if (i < EV_MAX) {
		ev.code[i] = e->code;
		ev.value[i] = e->value;
		ev.sync[i] = e->sync;
	}
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(PAW_NODE), on_input, NULL);

static void reset_events(void)
{
	atomic_set(&ev.n, 0);
}

static void stage_burst(uint8_t motion_byte, int16_t dx, int16_t dy)
{
	memset(fk.burst, 0, sizeof(fk.burst));
	fk.burst[0] = motion_byte;
	fk.burst[2] = (uint8_t)dx;
	fk.burst[3] = (uint8_t)((uint16_t)dx >> 8);
	fk.burst[4] = (uint8_t)dy;
	fk.burst[5] = (uint8_t)((uint16_t)dy >> 8);
}

/* ---- boot ------------------------------------------------------------------- */

ZTEST(paw3395_driver, test_boot_retries_id_then_sets_up)
{
	uint8_t pid;
	uint8_t rev;

	zassert_true(remappr_paw3395_is_running(paw));
	zassert_true(fk.id_reads >= 2U, "the bad first ID must be retried");
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_POWER_UP_RESET], 0x00U,
		      "NRESET is wired: no register reset");
	zassert_ok(remappr_paw3395_get_ids(paw, &pid, &rev));
	zassert_equal(pid, REMAPPR_PAW3395_PRODUCT_ID);
	zassert_equal(rev, 0x02U);

	/* 1600 CPI on both axes, applied. */
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_RES_X_L], 0x1FU);
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_RES_Y_L], 0x1FU);
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_SET_RESOLUTION], 0x01U);
	/* lift-height-2mm, in bank 0x0C. */
	zassert_equal(boot_regs[REMAPPR_PAW3395_BANK_LIFT][REMAPPR_PAW3395_REG_LIFT_CONFIG] &
			      REMAPPR_PAW3395_LIFT_HEIGHT,
		      REMAPPR_PAW3395_LIFT_CONFIG_2MM);
	/* invert-y on the power-up 0x40: Axis_Control written absolutely. */
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_AXIS_CTRL], 0x00U);
	/* Active-low MOTION, separate X/Y; rest modes on; high performance. */
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_MOTION_CTRL], REMAPPR_PAW3395_RES_MOD);
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] &
			      (REMAPPR_PAW3395_PERF_AWAKE | REMAPPR_PAW3395_PERF_MODE),
		      0x00U);
	zassert_equal(boot_regs[0x05][0x61], 0x31U, "the high-performance table");
	/* Angle tune -10 (the overlay's), enabled. */
	zassert_equal(boot_regs[REMAPPR_PAW3395_BANK_ANGLE_TUNE][REMAPPR_PAW3395_REG_ANGLE_TUNE1],
		      0xF6U);
	zassert_true(boot_regs[REMAPPR_PAW3395_BANK_ANGLE_TUNE][REMAPPR_PAW3395_REG_ANGLE_TUNE2] &
		     REMAPPR_PAW3395_ANGLE_TUNE_EN);
	/* rest3-period-ms = 8 (the overlay's). */
	zassert_equal(boot_regs[0][REMAPPR_PAW3395_REG_REST3_PERIOD], 1U);
}

/* §6.2: the 0x6C reads 1 ms apart, ±1 %, from the first poll to the last. */
static void assert_poll_pace(unsigned int from, unsigned int to)
{
	for (unsigned int i = from + 1U; i < to; i++) {
		const uint32_t us = k_cyc_to_us_floor32(fk.poll_cyc[i] - fk.poll_cyc[i - 1U]);

		zassert_within(us, 1000U, 10U, "poll %u came %u us after the last", i, us);
	}
}

ZTEST(paw3395_driver, test_boot_poll_keeps_its_pace)
{
	/* Third read hits: three reads, two waits. */
	zassert_true(fk.poll_stamps >= 3U);
	assert_poll_pace(0U, 3U);
}

/* ---- motion ------------------------------------------------------------------ */

ZTEST(paw3395_driver, test_motion_is_x_then_y_with_sync)
{
	reset_events();
	stage_burst(REMAPPR_PAW3395_MOTION_MOT, 5, -3);
	fk.release_on_burst = true;
	gpio_emul_input_set(motion.port, motion.pin, 0);
	k_msleep(20);

	zassert_equal(atomic_get(&ev.n), 2);
	zassert_equal(ev.code[0], INPUT_REL_X);
	zassert_equal(ev.value[0], 5);
	zassert_false(ev.sync[0]);
	zassert_equal(ev.code[1], INPUT_REL_Y);
	zassert_equal(ev.value[1], -3);
	zassert_true(ev.sync[1]);
	/* Read (and, synchronous input, reported) on the driver's own queue. */
	zassert_not_equal(ev.thread, k_work_queue_thread_get(&k_sys_work_q));
}

ZTEST(paw3395_driver, test_lifted_motion_is_dropped)
{
	reset_events();
	stage_burst(REMAPPR_PAW3395_MOTION_MOT | REMAPPR_PAW3395_MOTION_LIFTED, 7, 7);
	fk.release_on_burst = true;
	gpio_emul_input_set(motion.port, motion.pin, 0);
	k_msleep(20);
	zassert_equal(atomic_get(&ev.n), 0);
}

ZTEST(paw3395_driver, test_held_line_reads_once_per_period)
{
	struct remappr_paw3395_stats before;
	struct remappr_paw3395_stats after;

	zassert_ok(remappr_paw3395_get_stats(paw, &before));
	zassert_ok(remappr_paw3395_set_period_us(paw, 10000U));
	reset_events();
	stage_burst(REMAPPR_PAW3395_MOTION_MOT, 1, 0);
	fk.release_on_burst = false; /* MOTION stays low */
	gpio_emul_input_set(motion.port, motion.pin, 0);
	k_msleep(55);
	gpio_emul_input_set(motion.port, motion.pin, 1);
	k_msleep(15);
	zassert_ok(remappr_paw3395_get_stats(paw, &after));

	const unsigned int reads = after.samples - before.samples;

	/* 55 ms at 10 ms: about six reads, never a flood. */
	zassert_true(reads >= 4U && reads <= 7U, "%u reads", reads);
	zassert_equal(atomic_get(&ev.n), (atomic_val_t)(2U * reads));
	zassert_ok(remappr_paw3395_set_period_us(paw, 0U));
}

ZTEST(paw3395_driver, test_held_line_keeps_a_1khz_pace)
{
	struct remappr_paw3395_stats before;
	struct remappr_paw3395_stats after;

	zassert_ok(remappr_paw3395_get_stats(paw, &before));
	zassert_ok(remappr_paw3395_set_period_us(paw, 1000U));
	reset_events();
	stage_burst(REMAPPR_PAW3395_MOTION_MOT, 1, 0);
	fk.release_on_burst = false; /* MOTION stays low */
	gpio_emul_input_set(motion.port, motion.pin, 0);
	k_msleep(200);
	gpio_emul_input_set(motion.port, motion.pin, 1);
	k_msleep(5);
	zassert_ok(remappr_paw3395_get_stats(paw, &after));

	const unsigned int reads = after.samples - before.samples;

	/* Start to start on a fixed timeline: 200 ms is 200 reads (one at the
	 * edge, then one a period). Paced from the end of each read, with the
	 * tick a relative timeout adds, it came to about 180. */
	zassert_true(reads >= 199U && reads <= 202U, "%u reads", reads);
	zassert_equal(atomic_get(&ev.n), (atomic_val_t)(2U * reads));
	zassert_ok(remappr_paw3395_set_period_us(paw, 0U));
}

ZTEST(paw3395_driver, test_sample_reports_the_frame_readings)
{
	struct remappr_paw3395_motion m;
	struct remappr_paw3395_stats st;

	stage_burst(REMAPPR_PAW3395_MOTION_MOT | 0x01U, 0, 0);
	fk.burst[1] = 0xB7U;
	fk.burst[6] = 0x50U;  /* SQUAL       */
	fk.burst[7] = 0x40U;  /* RawData_Sum */
	fk.burst[8] = 0x70U;
	fk.burst[9] = 0x05U;
	fk.burst[10] = 0x01U; /* Shutter_Upper */
	fk.burst[11] = 0x23U;
	zassert_ok(remappr_paw3395_sample(paw, &m));
	zassert_equal(m.op_mode, 1U);
	zassert_equal(m.squal, 0x50U);
	zassert_equal(m.rawdata_sum, 0x40U);
	zassert_equal(m.rawdata_max, 0x70U);
	zassert_equal(m.rawdata_min, 0x05U);
	zassert_equal(m.shutter, 0x0123U);
	zassert_ok(remappr_paw3395_get_stats(paw, &st));
	zassert_equal(st.last.squal, 0x50U);
	zassert_true(st.samples > 0U);
}

/* ---- settings ------------------------------------------------------------------- */

ZTEST(paw3395_driver, test_set_cpi_at_run_time)
{
	zassert_ok(remappr_paw3395_set_cpi(paw, 26000U));
	/* 26000 -> 0x0207, and ripple control on from 9000 up. */
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_X_L], 0x07U);
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_X_H], 0x02U);
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_Y_L], 0x07U);
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_Y_H], 0x02U);
	zassert_true(fk.regs[0][REMAPPR_PAW3395_REG_RIPPLE_CTRL] & REMAPPR_PAW3395_RIPPLE_EN);

	zassert_ok(remappr_paw3395_set_cpi_xy(paw, 800U, 1600U));
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_X_L], 15U);
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_Y_L], 31U);
	zassert_false(fk.regs[0][REMAPPR_PAW3395_REG_RIPPLE_CTRL] & REMAPPR_PAW3395_RIPPLE_EN);

	struct remappr_paw3395_cfg c;

	zassert_ok(remappr_paw3395_get_config(paw, &c));
	zassert_equal(c.cpi_x, 800U);
	zassert_equal(c.cpi_y, 1600U);
	zassert_ok(remappr_paw3395_set_cpi(paw, 1600U));
}

ZTEST(paw3395_driver, test_set_mode_rewrites_what_it_overwrites)
{
	const struct remappr_paw3395_rest rest = {.rest1_period_ms = 3U};

	zassert_ok(remappr_paw3395_set_rest(paw, &rest));
	zassert_ok(remappr_paw3395_set_mode(paw, REMAPPR_PAW3395_MODE_OFFICE));
	zassert_equal(fk.regs[0x05][0x51], 0x28U, "the office table");
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] & REMAPPR_PAW3395_PERF_MODE,
		      2U);
	/* Office writes Rest1 = 10 ms; the set 3 ms is written after it. */
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_REST1_PERIOD], 3U);

	zassert_ok(remappr_paw3395_set_mode(paw, REMAPPR_PAW3395_MODE_CORDED_GAMING));
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE], 0x83U);

	zassert_ok(remappr_paw3395_set_mode(paw, REMAPPR_PAW3395_MODE_HIGH_PERFORMANCE));
	zassert_equal(fk.regs[0x05][0x51], 0x40U);
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] &
			      (REMAPPR_PAW3395_PERF_AWAKE | REMAPPR_PAW3395_PERF_MODE),
		      0x00U, "rest modes back on after corded gaming");
	zassert_equal(remappr_paw3395_set_mode(paw, REMAPPR_PAW3395_MODE_COUNT), -EINVAL);
}

ZTEST(paw3395_driver, test_angle_snap_tune_axis_awake)
{
	zassert_ok(remappr_paw3395_set_angle_snap(paw, true));
	zassert_true(fk.regs[0][REMAPPR_PAW3395_REG_ANGLE_SNAP] & REMAPPR_PAW3395_ANGLE_SNAP_EN);
	zassert_ok(remappr_paw3395_set_angle_snap(paw, false));
	zassert_false(fk.regs[0][REMAPPR_PAW3395_REG_ANGLE_SNAP] & REMAPPR_PAW3395_ANGLE_SNAP_EN);

	zassert_ok(remappr_paw3395_set_angle_tune(paw, 30));
	zassert_equal(fk.regs[0x05][REMAPPR_PAW3395_REG_ANGLE_TUNE1], 0x1EU);
	zassert_ok(remappr_paw3395_set_angle_tune(paw, 0));
	zassert_false(fk.regs[0x05][REMAPPR_PAW3395_REG_ANGLE_TUNE2] &
		      REMAPPR_PAW3395_ANGLE_TUNE_EN);
	zassert_equal(fk.bank, 0U);

	/* Twice the same mounting: the same register, never flipped back. */
	zassert_ok(remappr_paw3395_set_axis(paw, true, false, true));
	zassert_ok(remappr_paw3395_set_axis(paw, true, false, true));
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_AXIS_CTRL], 0x80U);
	zassert_ok(remappr_paw3395_set_axis(paw, false, false, true));
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_AXIS_CTRL], 0x00U);

	zassert_ok(remappr_paw3395_set_awake(paw, true));
	zassert_true(fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] & REMAPPR_PAW3395_PERF_AWAKE);
	zassert_ok(remappr_paw3395_set_awake(paw, false));
	zassert_false(fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] & REMAPPR_PAW3395_PERF_AWAKE);
}

ZTEST(paw3395_driver, test_rest_hold_writes_only_on_a_change)
{
	uint8_t *perf = &fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE];

	zassert_ok(remappr_paw3395_set_awake(paw, true));

	/* Active and idle both hold nothing: the sensor is not touched. */
	unsigned int start = fk.xfers;

	zassert_ok(remappr_paw3395_set_rest_hold(paw, false));
	zassert_equal(fk.xfers, start, "no change, no bus traffic");

	/* Into sleep: the rest modes run whatever AWAKE says. */
	zassert_ok(remappr_paw3395_set_rest_hold(paw, true));
	zassert_true(fk.xfers > start);
	zassert_false(*perf & REMAPPR_PAW3395_PERF_AWAKE);
	start = fk.xfers;
	zassert_ok(remappr_paw3395_set_rest_hold(paw, true));
	zassert_equal(fk.xfers, start, "still asleep: no bus traffic");

	/* Out of it: AWAKE in force again. */
	zassert_ok(remappr_paw3395_set_rest_hold(paw, false));
	zassert_true(*perf & REMAPPR_PAW3395_PERF_AWAKE);
	zassert_ok(remappr_paw3395_set_awake(paw, false));
}

ZTEST(paw3395_driver, test_rest_timings)
{
	const struct remappr_paw3395_rest want = {.run_downshift_ms = 1000U,
						  .rest2_downshift_ms = 600000U};
	struct remappr_paw3395_rest got;

	zassert_ok(remappr_paw3395_set_rest(paw, &want));
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RUN_DOWNSHIFT], 156U);
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RUN_DOWNSHIFT_MULT] & 0x0FU, 6U);
	zassert_ok(remappr_paw3395_get_rest(paw, &got));
	zassert_within(got.run_downshift_ms, 1000U, 10U);
	zassert_equal(got.rest3_period_ms, 8U);
}

/* ---- procedures -------------------------------------------------------------------- */

ZTEST(paw3395_driver, test_observe)
{
	uint8_t val = 0U;

	fk.observation = REMAPPR_PAW3395_OBSERVATION_OK_B;
	zassert_ok(remappr_paw3395_observe(paw, &val));
	zassert_equal(val, 0xBFU);
	fk.observation = 0x80U; /* never set again: an upset chip */
	zassert_equal(remappr_paw3395_observe(paw, &val), -EIO);
	zassert_equal(val, 0x80U);
	fk.observation = REMAPPR_PAW3395_OBSERVATION_OK_A;
}

ZTEST(paw3395_driver, test_grab_frame)
{
	static uint8_t px[REMAPPR_PAW3395_FRAME_PIXELS];

	stage_burst(0x00U, 0, 0); /* run mode */
	fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] = 0x02U;
	zassert_ok(remappr_paw3395_grab_frame(paw, px));
	for (size_t i = 0U; i < ARRAY_SIZE(px); i++) {
		zassert_equal(px[i], i & REMAPPR_PAW3395_RAWDATA_MASK, "pixel %zu", i);
	}
	zassert_equal(fk.pixels, REMAPPR_PAW3395_FRAME_PIXELS);
	/* Performance put back, the grab registers cleared (§7.1 12-14). */
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE], 0x02U);
	zassert_equal(fk.regs[0][0x50], 0x00U);
	zassert_equal(fk.regs[0][0x55], 0x00U);
	fk.regs[0][REMAPPR_PAW3395_REG_PERFORMANCE] = 0x00U;
}

ZTEST(paw3395_driver, test_lift_calibration_passes_and_applies)
{
	struct remappr_paw3395_lift_cal cal;
	uint8_t val;

	fk.cal_status = 0xA5U; /* bits 3:0 = 5 */
	zassert_ok(remappr_paw3395_lift_cal_start(paw));
	zassert_equal(fk.regs[0x04][0x40], 0xC1U, "§7.5.1 3q");
	zassert_equal(fk.bank, 0x04U);
	/* Everything else waits for the stop. */
	zassert_equal(remappr_paw3395_set_cpi(paw, 800U), -EBUSY);
	zassert_equal(remappr_paw3395_reg_read(paw, 0x00U, &val), -EBUSY);

	zassert_ok(remappr_paw3395_lift_cal_stop(paw, &cal));
	zassert_equal(cal.a, 0x33U);
	zassert_equal(cal.b, 0x0CU);
	zassert_equal(cal.c, 0x30U);
	zassert_equal(fk.bank, 0U);
	/* The lift in force again: 2 mm (the overlay's). */
	zassert_equal(fk.regs[0x0C][0x4E] & REMAPPR_PAW3395_LIFT_HEIGHT,
		      REMAPPR_PAW3395_LIFT_CONFIG_2MM);

	zassert_ok(remappr_paw3395_set_lift(paw, REMAPPR_PAW3395_LIFT_CALIBRATED, &cal));
	zassert_equal(fk.regs[0x0C][0x41], 0x33U, "§7.5.2 VarA");
	zassert_equal(fk.regs[0x0C][0x43], 0x30U, "VarC");
	zassert_equal(fk.regs[0x0C][0x44], 0x0CU, "VarB");

	/* Leaving it runs §7.5.3, then the universal setting. */
	zassert_ok(remappr_paw3395_set_lift(paw, REMAPPR_PAW3395_LIFT_2MM, NULL));
	zassert_equal(fk.regs[0x0C][0x41], 0x25U);
	zassert_equal(fk.regs[0x0C][0x4E] & REMAPPR_PAW3395_LIFT_HEIGHT,
		      REMAPPR_PAW3395_LIFT_CONFIG_2MM);
	zassert_equal(remappr_paw3395_set_lift(paw, REMAPPR_PAW3395_LIFT_CALIBRATED, NULL),
		      -EINVAL);
}

ZTEST(paw3395_driver, test_lift_calibration_fails)
{
	fk.cal_status = 0x00U;
	zassert_ok(remappr_paw3395_lift_cal_start(paw));
	zassert_equal(remappr_paw3395_lift_cal_stop(paw, NULL), -EAGAIN);
	zassert_equal(fk.bank, 0U);
	zassert_equal(remappr_paw3395_lift_cal_stop(paw, NULL), -EALREADY);
	fk.cal_status = REMAPPR_PAW3395_LIFT_CAL_PASS;
	/* Motion runs again. */
	zassert_ok(remappr_paw3395_set_cpi(paw, 1600U));
}

ZTEST(paw3395_driver, test_aided_calibration)
{
	struct remappr_paw3395_lift_cal cal = {0x33U, 0x0CU, 0x30U};
	struct remappr_paw3395_motion m;
	uint32_t n = 0U;

	zassert_equal(remappr_paw3395_lift_cal_aid_result(paw, &cal, &n), -ENODATA);
	zassert_ok(remappr_paw3395_lift_cal_aid(paw, &cal));
	/* Moving, dark, a low SQUAL2 ratio: a unique surface (§7.5.1.1). */
	stage_burst(REMAPPR_PAW3395_MOTION_MOT, 0, 0);
	fk.burst[6] = 100U;
	fk.burst[7] = 40U;
	fk.burst[14] = 20U;
	for (uint32_t i = 0U; i < REMAPPR_PAW3395_AID_SAMPLES - 1U; i++) {
		zassert_ok(remappr_paw3395_sample(paw, &m));
	}
	zassert_true(m.has_squal2, "15-byte bursts while counting");
	zassert_equal(remappr_paw3395_lift_cal_aid_result(paw, &cal, &n), -EBUSY);
	zassert_equal(n, REMAPPR_PAW3395_AID_SAMPLES - 1U);
	zassert_ok(remappr_paw3395_sample(paw, &m));
	zassert_ok(remappr_paw3395_lift_cal_aid_result(paw, &cal, &n));
	zassert_equal(cal.a, 0x25U);
	zassert_equal(cal.b, 0x0CU);
	zassert_equal(cal.c, 0x2DU);
	/* Back to 12-byte bursts. */
	zassert_ok(remappr_paw3395_sample(paw, &m));
	zassert_false(m.has_squal2);
}

ZTEST(paw3395_driver, test_register_access)
{
	uint8_t val = 0U;

	zassert_ok(remappr_paw3395_reg_write(paw, REMAPPR_PAW3395_ADDR(0x0C, 0x4E), 0x0AU));
	zassert_equal(fk.regs[0x0C][0x4E], 0x0AU);
	zassert_equal(fk.bank, 0U, "bank 0 again");
	zassert_ok(remappr_paw3395_reg_read(paw, REMAPPR_PAW3395_ADDR(0x0C, 0x4E), &val));
	zassert_equal(val, 0x0AU);
	zassert_ok(remappr_paw3395_reg_read(paw, REMAPPR_PAW3395_REG_INV_PRODUCT_ID, &val));
	zassert_equal(val, REMAPPR_PAW3395_INV_PRODUCT_ID);
	zassert_equal(remappr_paw3395_reg_write(paw, REMAPPR_PAW3395_REG_BANK, 1U), -EINVAL);
	zassert_equal(remappr_paw3395_reg_read(paw, 0x80U, &val), -EINVAL);
}

ZTEST(paw3395_driver, test_shutdown_and_wake)
{
	struct remappr_paw3395_motion m;
	struct remappr_paw3395_stats before;
	struct remappr_paw3395_stats st;
	const unsigned int shutdowns = fk.shutdowns;

	zassert_equal(remappr_paw3395_wake(paw), -EALREADY);
	zassert_ok(remappr_paw3395_get_stats(paw, &before));
	zassert_ok(remappr_paw3395_set_cpi(paw, 3200U));
	zassert_ok(remappr_paw3395_shutdown(paw));
	zassert_equal(fk.shutdowns, shutdowns + 1U);
	zassert_false(remappr_paw3395_is_running(paw));
	zassert_equal(remappr_paw3395_sample(paw, &m), -EAGAIN);
	/* Settings still take, for the next power-up. */
	zassert_ok(remappr_paw3395_set_cpi(paw, 6400U));

	memset(fk.regs[0], 0, sizeof(fk.regs[0]));
	fk.regs[0][REMAPPR_PAW3395_REG_INV_PRODUCT_ID] = REMAPPR_PAW3395_INV_PRODUCT_ID;
	zassert_ok(remappr_paw3395_wake(paw));
	for (int i = 0; i < 50 && !remappr_paw3395_is_running(paw); i++) {
		k_msleep(10);
	}
	zassert_true(remappr_paw3395_is_running(paw));
	zassert_equal(fk.regs[0][REMAPPR_PAW3395_REG_RES_X_L], 127U, "6400 after wake");
	zassert_ok(remappr_paw3395_get_stats(paw, &st));
	zassert_equal(st.resets, before.resets + 1U);
	zassert_ok(remappr_paw3395_set_cpi(paw, 1600U));
}

/* A power-up whose 0x6C poll takes a while sleeps between its reads: the bus
 * lock is free in between (it used to be held, spinning, the whole poll), and
 * the reads still come 1 ms apart. */
ZTEST(paw3395_driver, test_power_up_poll_frees_the_bus_between_reads)
{
	struct remappr_paw3395_stats st;
	const unsigned int misses = 6U;
	unsigned int between = 0U;

	zassert_ok(remappr_paw3395_shutdown(paw));
	fk.poll_hit = fk.poll_reads + misses + 1U;
	fk.poll_stamps = 0U;
	zassert_ok(remappr_paw3395_wake(paw));
	for (int i = 0; i < 2000 && !remappr_paw3395_is_running(paw); i++) {
		const unsigned int before = fk.poll_reads;

		zassert_ok(remappr_paw3395_get_stats(paw, &st));
		/* Taken mid-poll, with at most the one read it waited out. */
		between += before < fk.poll_hit - 1U && fk.poll_reads - before <= 1U &&
			   fk.poll_stamps > 0U;
		k_usleep(100);
	}
	zassert_true(remappr_paw3395_is_running(paw));
	zassert_true(between >= misses, "the lock was free mid-poll %u times", between);
	assert_poll_pace(0U, misses + 1U);
}

#if defined(CONFIG_REMAPPR_PAW3395_ADAPTER)
/* The adapter registered the sensor as a part, under its registry class. */
ZTEST(paw3395_driver, test_registered_as_a_part)
{
	zassert_equal(remappr_part_count(), 1, "one PAW3395 node, one part");
	zassert_equal(remappr_part_at(0)->dev, paw);
	zassert_equal(remappr_part_at(0)->desc->cls, REMAPPR_SENSOR_CLASS_POINTER);
	zassert_equal(remappr_part_find(REMAPPR_SENSOR_CLASS_POINTER, REMAPPR_SENSOR_RESOLUTION),
		      0);
}
#else
ZTEST(paw3395_driver, test_registered_as_a_part)
{
	ztest_test_skip(); /* the .part scenario builds the adapter */
}
#endif

static void *suite_setup(void)
{
	/* MOTION idles high (nothing to read) until a test pulls it. */
	gpio_emul_input_set(motion.port, motion.pin, 1);
	for (int i = 0; i < 100 && !remappr_paw3395_is_running(paw); i++) {
		k_msleep(10);
	}
	memcpy(boot_regs, fk.regs, sizeof(boot_regs));
	return NULL;
}

ZTEST_SUITE(paw3395_driver, NULL, suite_setup, NULL, NULL, NULL);
