/*
 * PixArt PAW3395 optical sensor: what to send it and what it answers — the
 * pure core behind drivers/input/paw3395/remappr_paw3395.c (docs/plans/paw3395-driver-plan.md).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * Facts are from the PAW3395DM-T6QU Product Datasheet v0.8 (PixArt, 13 Jan
 * 2021, 11075EN); section numbers below are that document's. Nothing here
 * touches a bus: the driver performs the actions this core hands it.
 */
// pattern-check: skip pure register map, step tables and value helpers, no GoF abstraction
#ifndef REMAPPR_PAW3395_PROTO_H_
#define REMAPPR_PAW3395_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Registers (§8.1) ---------------------------------------------------- */

#define REMAPPR_PAW3395_REG_PRODUCT_ID          0x00U
#define REMAPPR_PAW3395_REG_REVISION_ID         0x01U
#define REMAPPR_PAW3395_REG_MOTION              0x02U
#define REMAPPR_PAW3395_REG_DELTA_X_L           0x03U
#define REMAPPR_PAW3395_REG_DELTA_X_H           0x04U
#define REMAPPR_PAW3395_REG_DELTA_Y_L           0x05U
#define REMAPPR_PAW3395_REG_DELTA_Y_H           0x06U
#define REMAPPR_PAW3395_REG_SQUAL               0x07U
#define REMAPPR_PAW3395_REG_RAWDATA_SUM         0x08U
#define REMAPPR_PAW3395_REG_MAXIMUM_RAWDATA     0x09U
#define REMAPPR_PAW3395_REG_MINIMUM_RAWDATA     0x0AU
#define REMAPPR_PAW3395_REG_SHUTTER_LOWER       0x0BU
#define REMAPPR_PAW3395_REG_SHUTTER_UPPER       0x0CU
#define REMAPPR_PAW3395_REG_OBSERVATION         0x15U
#define REMAPPR_PAW3395_REG_MOTION_BURST        0x16U
#define REMAPPR_PAW3395_REG_POWER_UP_RESET      0x3AU
#define REMAPPR_PAW3395_REG_SHUTDOWN            0x3BU
#define REMAPPR_PAW3395_REG_PERFORMANCE         0x40U
#define REMAPPR_PAW3395_REG_SET_RESOLUTION      0x47U
#define REMAPPR_PAW3395_REG_RES_X_L             0x48U
#define REMAPPR_PAW3395_REG_RES_X_H             0x49U
#define REMAPPR_PAW3395_REG_RES_Y_L             0x4AU
#define REMAPPR_PAW3395_REG_RES_Y_H             0x4BU
#define REMAPPR_PAW3395_REG_ANGLE_SNAP          0x56U
#define REMAPPR_PAW3395_REG_RAWDATA_GRAB        0x58U
#define REMAPPR_PAW3395_REG_RAWDATA_GRAB_STATUS 0x59U
#define REMAPPR_PAW3395_REG_RIPPLE_CTRL         0x5AU
#define REMAPPR_PAW3395_REG_AXIS_CTRL           0x5BU
#define REMAPPR_PAW3395_REG_MOTION_CTRL         0x5CU
#define REMAPPR_PAW3395_REG_INV_PRODUCT_ID      0x5FU
#define REMAPPR_PAW3395_REG_RUN_DOWNSHIFT       0x77U
#define REMAPPR_PAW3395_REG_REST1_PERIOD        0x78U
#define REMAPPR_PAW3395_REG_REST1_DOWNSHIFT     0x79U
#define REMAPPR_PAW3395_REG_REST2_PERIOD        0x7AU
#define REMAPPR_PAW3395_REG_REST2_DOWNSHIFT     0x7BU
#define REMAPPR_PAW3395_REG_REST3_PERIOD        0x7CU
#define REMAPPR_PAW3395_REG_RUN_DOWNSHIFT_MULT  0x7DU
#define REMAPPR_PAW3395_REG_REST_DOWNSHIFT_MULT 0x7EU
#define REMAPPR_PAW3395_REG_BANK                0x7FU

/* Banked registers (§8.1 note 2): select the bank in 0x7F, access the low
 * byte, select bank 0 again. A 16-bit address is bank << 8 | register. */
#define REMAPPR_PAW3395_BANK_ANGLE_TUNE         0x05U
#define REMAPPR_PAW3395_REG_ANGLE_TUNE1         0x77U
#define REMAPPR_PAW3395_REG_ANGLE_TUNE2         0x78U
#define REMAPPR_PAW3395_BANK_LIFT               0x0CU
#define REMAPPR_PAW3395_REG_LIFT_CONFIG         0x4EU
#define REMAPPR_PAW3395_ADDR(bank, reg)         ((uint16_t)(((bank) << 8) | (reg)))
#define REMAPPR_PAW3395_REG_MAX                 0x7FU /* 7-bit register field */

#define REMAPPR_PAW3395_PRODUCT_ID         0x51U
#define REMAPPR_PAW3395_INV_PRODUCT_ID     0xAEU
#define REMAPPR_PAW3395_POWER_UP_RESET_KEY 0x5AU
#define REMAPPR_PAW3395_SHUTDOWN_KEY       0xB6U

/* Register bits (§8.2). */
#define REMAPPR_PAW3395_MOTION_MOT       0x80U /* deltas valid              */
#define REMAPPR_PAW3395_MOTION_LIFTED    0x08U /* off the surface           */
#define REMAPPR_PAW3395_MOTION_OP_MODE   0x03U /* run, rest1, rest2, rest3  */
#define REMAPPR_PAW3395_PERF_AWAKE       0x80U /* 1: rest modes off         */
#define REMAPPR_PAW3395_PERF_MODE        0x03U /* 0x40 bits 1:0 (§7.3)      */
#define REMAPPR_PAW3395_RIPPLE_EN        0x80U
#define REMAPPR_PAW3395_ANGLE_SNAP_EN    0x80U
#define REMAPPR_PAW3395_ANGLE_TUNE_EN    0x80U
#define REMAPPR_PAW3395_AXIS_SWAP_XY     0x80U
#define REMAPPR_PAW3395_AXIS_INV_Y       0x40U
#define REMAPPR_PAW3395_AXIS_INV_X       0x20U
#define REMAPPR_PAW3395_AXIS_MASK        0xE0U
#define REMAPPR_PAW3395_MOT_SET          0x80U /* MOTION pin active high    */
/* RES_MOD: the field row and the 0x02 default put it at bit 1 (the bit
 * description row says 2). 1 = X and Y resolution set separately. */
#define REMAPPR_PAW3395_RES_MOD          0x02U
#define REMAPPR_PAW3395_GRAB_PG_VALID    0x80U
#define REMAPPR_PAW3395_GRAB_PG_FIRST    0x40U
#define REMAPPR_PAW3395_RAWDATA_MASK     0x7FU /* 7-bit pixel ADC value     */
#define REMAPPR_PAW3395_SHUTTER_UPPER_MASK 0x0FU
#define REMAPPR_PAW3395_RUN_M_MASK       0x0FU /* 0x7D bits 3:0             */
#define REMAPPR_PAW3395_REST2_M_MASK     0x70U /* 0x7E bits 6:4             */
#define REMAPPR_PAW3395_REST1_M_MASK     0x07U /* 0x7E bits 2:0             */
#define REMAPPR_PAW3395_LIFT_HEIGHT      0x03U /* Lift_Config: 0 = 1 mm, 2 = 2 mm */
#define REMAPPR_PAW3395_LIFT_CONFIG_2MM  0x02U
#define REMAPPR_PAW3395_LIFT_CAL_STATUS  0x0FU /* §7.5.1 step 6: 0x4C bits 3:0 */
#define REMAPPR_PAW3395_LIFT_CAL_PASS    0x05U

/* What the §6.2 setting leaves in Axis_Control (step 127): INV_Y only. */
#define REMAPPR_PAW3395_POWER_UP_AXIS    0x40U

/* Readings (§8.2). */
#define REMAPPR_PAW3395_SQUAL_MAX        0xB6U
#define REMAPPR_PAW3395_RAWDATA_SUM_MAX  0xA0U
#define REMAPPR_PAW3395_RAWDATA_MAX      127U
#define REMAPPR_PAW3395_OBSERVATION_OK_A 0xB7U
#define REMAPPR_PAW3395_OBSERVATION_OK_B 0xBFU
#define REMAPPR_PAW3395_FRAME_SIDE       36U   /* §7.1: 36 x 36 pixels      */
#define REMAPPR_PAW3395_FRAME_PIXELS     1296U

/* ---- Timing (§2.4 Table 4, §6.1, §7.2) ----------------------------------- */

#define REMAPPR_PAW3395_SCLK_MAX_HZ      10000000U
#define REMAPPR_PAW3395_T_SRAD_US        2U  /* address -> first data bit   */
#define REMAPPR_PAW3395_T_AFTER_WRITE_US 5U  /* tSWW / tSWR                 */
#define REMAPPR_PAW3395_T_AFTER_READ_US  2U  /* tSRW / tSRR                 */
#define REMAPPR_PAW3395_T_SCLK_NCS_W_US  1U  /* last clock -> NCS on a write */
#define REMAPPR_PAW3395_T_BEXIT_US       1U  /* NCS high after a burst (500 ns) */
#define REMAPPR_PAW3395_SUPPLY_MS        50U /* supplies up -> reset        */
#define REMAPPR_PAW3395_RESET_MS         5U  /* reset -> power-up setting   */
#define REMAPPR_PAW3395_T_MOT_RST_MS     50U /* reset -> valid motion       */
#define REMAPPR_PAW3395_T_STDWN_MS       500U /* shutdown -> low current    */
#define REMAPPR_PAW3395_T_WAKEUP_MS      50U /* shutdown exit -> valid motion */
#define REMAPPR_PAW3395_POLL_EVERY_MS    1U  /* §6.2 step 139, +/- 1 %      */
#define REMAPPR_PAW3395_POLL_MAX         60U
/* "Continuously read" (§7.1, §7.5.1): 1 ms apart, long enough to outlast a
 * Rest3 response (< 1000 ms, §7.6 Table 11). */
#define REMAPPR_PAW3395_POLL_LONG_MAX    1100U
/* Back-to-back reads, for flags that turn within a pixel time. */
#define REMAPPR_PAW3395_POLL_SPIN_MAX    1000U

/* ---- Steps and the sequencer ------------------------------------------- */

/** What one step of a register sequence does. */
enum remappr_paw3395_op {
	/** Write @c val to @c reg. */
	REMAPPR_PAW3395_OP_WRITE = 0,
	/** Wait @c val milliseconds. */
	REMAPPR_PAW3395_OP_DELAY_MS,
	/** Read @c reg every POLL_EVERY_MS (±1 %: the wait is marked precise)
	 *  until (value & mask) equals @c val, at most POLL_MAX reads; a @c mask
	 *  of 0 compares the whole byte. The WRITE_ON_TIMEOUT steps that follow
	 *  run only when it never does. */
	REMAPPR_PAW3395_OP_POLL,
	/** A write that runs only when the last POLL timed out. */
	REMAPPR_PAW3395_OP_WRITE_ON_TIMEOUT,
	/** Read @c reg and keep its other bits: write (old & ~mask) | val. */
	REMAPPR_PAW3395_OP_SET_BITS,
	/** Read @c reg and flip the bits in @c val. */
	REMAPPR_PAW3395_OP_FLIP_BITS,
	/** Read @c reg and drop the value (clears latched motion, §6.1 step 7);
	 *  the driver keeps it as the last read. */
	REMAPPR_PAW3395_OP_READ,
	/** As POLL, at most POLL_LONG_MAX reads, 1 ms apart, not precise. */
	REMAPPR_PAW3395_OP_POLL_LONG,
	/** As POLL, back to back, at most POLL_SPIN_MAX reads. */
	REMAPPR_PAW3395_OP_POLL_SPIN,
	/** Read @c reg into variable @c mask. */
	REMAPPR_PAW3395_OP_READ_VAR,
	/** Write variable @c mask to @c reg. */
	REMAPPR_PAW3395_OP_WRITE_VAR,
	/** Store @c val into variable @c mask. */
	REMAPPR_PAW3395_OP_LOAD_VAR,
};

struct remappr_paw3395_step {
	uint8_t op;
	uint8_t reg;
	uint8_t val;
	uint8_t mask; /* SET_BITS and polls: bits; *_VAR: the variable */
};

/** The datasheet's named variables (§7.1, §7.5): steps that read, write or
 *  store one name it in their @c mask. */
enum remappr_paw3395_var {
	REMAPPR_PAW3395_VAR_MODE = 0, /* Var_Mode: Performance before a procedure */
	REMAPPR_PAW3395_VAR_A,        /* VarA, VarB, VarC: lift calibration     */
	REMAPPR_PAW3395_VAR_B,
	REMAPPR_PAW3395_VAR_C,
	REMAPPR_PAW3395_VAR_COUNT,
};

/** What the driver does next. */
enum remappr_paw3395_act_kind {
	REMAPPR_PAW3395_ACT_WRITE = 0,
	REMAPPR_PAW3395_ACT_READ,  /* then pass the value to the next call */
	REMAPPR_PAW3395_ACT_WAIT,  /* wait_us before the next call         */
	REMAPPR_PAW3395_ACT_DONE,
};

struct remappr_paw3395_act {
	uint8_t kind;
	uint8_t reg;
	uint8_t val;
	bool precise;     /* WAIT: the datasheet holds it to ±1 % */
	uint32_t wait_us;
};

/** Walks one step table. Plain data: no allocation, no clock. */
struct remappr_paw3395_seq {
	const struct remappr_paw3395_step *steps;
	size_t len;
	size_t pos;
	uint8_t *vars;     /* VAR_COUNT bytes, or NULL: *_VAR steps skipped */
	uint8_t phase;     /* inside a poll or a read-modify-write   */
	uint16_t polls;    /* reads so far of the current poll       */
	bool timed_out;    /* the last poll never matched            */
	bool any_timed_out;
};

void remappr_paw3395_seq_start(struct remappr_paw3395_seq *seq,
			       const struct remappr_paw3395_step *steps,
			       size_t len);

/** Give the sequence its variables (VAR_COUNT bytes, kept by the caller). */
void remappr_paw3395_seq_vars(struct remappr_paw3395_seq *seq, uint8_t *vars);

/**
 * The next action. @p read_val is the value of the READ this call follows
 * (ignored otherwise). Returns ACT_DONE once the table is through, and keeps
 * returning it.
 */
void remappr_paw3395_seq_next(struct remappr_paw3395_seq *seq,
			      uint8_t read_val,
			      struct remappr_paw3395_act *out);

/** True when any poll in the table ran out of reads without its value. */
bool remappr_paw3395_seq_timed_out(const struct remappr_paw3395_seq *seq);

/* ---- The datasheet's sequences (data) ------------------------------------ */

/** §6.2 power-up initialization register setting, steps 1-144: 137 writes, a
 *  1 ms wait, the 0x6C poll with its three fallback writes, five tail
 *  writes. Run after Power_Up_Reset (or NRESET) and RESET_MS. */
extern const struct remappr_paw3395_step remappr_paw3395_power_up[];
extern const size_t remappr_paw3395_power_up_len;

/** The other fixed sequences of §7. */
enum remappr_paw3395_seq_id {
	/** §6.2, as above. */
	REMAPPR_PAW3395_SEQ_POWER_UP = 0,
	/** §7.1 steps 2-9: rest off, wait for run mode, start the grab, wait for
	 *  the first pixel and read it (the last read). Saves Performance in
	 *  VAR_MODE. */
	REMAPPR_PAW3395_SEQ_GRAB_BEGIN,
	/** §7.1 steps 10-11: wait for PG_VALID, read one pixel (the last read). */
	REMAPPR_PAW3395_SEQ_GRAB_PIXEL,
	/** §7.1 steps 12-14, restoring Performance from VAR_MODE (§8.3) where
	 *  the datasheet writes the power-up 0x00. */
	REMAPPR_PAW3395_SEQ_GRAB_END,
	/** §7.2: enter shutdown. Only Power_Up_Reset may follow. */
	REMAPPR_PAW3395_SEQ_SHUTDOWN,
	/** §7.5.1 step 3: start lift cut-off calibration (Var_Mode saved). */
	REMAPPR_PAW3395_SEQ_LIFT_CAL_START,
	/** §7.5.1 steps 5-6: stop it and poll its status; timed out = failed. */
	REMAPPR_PAW3395_SEQ_LIFT_CAL_STOP,
	/** §7.5.1 step 6, failed: back to the universal 1 mm setting. */
	REMAPPR_PAW3395_SEQ_LIFT_CAL_FAILED,
	/** §7.5.1 step 7, passed: VarA read, VarB / VarC stored, mode restored. */
	REMAPPR_PAW3395_SEQ_LIFT_CAL_PASSED,
	/** §7.5.2: apply VarA / VarB / VarC. */
	REMAPPR_PAW3395_SEQ_LIFT_CAL_ENABLE,
	/** §7.5.3: drop the calibration, back to the universal 1 mm setting. */
	REMAPPR_PAW3395_SEQ_LIFT_CAL_DISABLE,
	REMAPPR_PAW3395_SEQ_COUNT,
};

/** The table for @p id, or NULL (and *len 0) for an unknown one. */
const struct remappr_paw3395_step *
remappr_paw3395_seq_table(enum remappr_paw3395_seq_id id, size_t *len);

/** §7.3 operating modes. HIGH_PERFORMANCE is where the power-up leaves it. */
enum remappr_paw3395_mode {
	REMAPPR_PAW3395_MODE_HIGH_PERFORMANCE = 0,
	REMAPPR_PAW3395_MODE_LOW_POWER,
	REMAPPR_PAW3395_MODE_OFFICE,
	REMAPPR_PAW3395_MODE_CORDED_GAMING,
	REMAPPR_PAW3395_MODE_COUNT,
};

/** The §7.3 table for @p mode, or NULL (and *len 0) for an unknown mode. */
const struct remappr_paw3395_step *
remappr_paw3395_mode_steps(enum remappr_paw3395_mode mode, size_t *len);

/* ---- Values -------------------------------------------------------------- */

#define REMAPPR_PAW3395_CPI_MIN    50U
#define REMAPPR_PAW3395_CPI_MAX    26000U
#define REMAPPR_PAW3395_CPI_STEP   50U
/* §8.2 Resolution: ripple control recommended from here up. */
#define REMAPPR_PAW3395_RIPPLE_CPI 9000U

/** @p cpi within 50..26000, rounded down to a 50 step. */
uint16_t remappr_paw3395_cpi_clamp(uint32_t cpi);

/** The RESOLUTION_X/Y value for @p cpi (clamped first): cpi / 50 - 1. */
uint16_t remappr_paw3395_res_code(uint32_t cpi);

/** The CPI a RESOLUTION_X/Y value selects: (code + 1) * 50. */
uint32_t remappr_paw3395_res_cpi(uint16_t code);

#define REMAPPR_PAW3395_BURST_LEN        12U /* §5.7.1                 */
#define REMAPPR_PAW3395_BURST_LEN_SQUAL2 15U /* §7.5.1.1: byte 14 SQUAL2 */

/** One motion burst (§5.7.1, §7.5.1.1), decoded. */
struct remappr_paw3395_motion {
	int16_t dx;
	int16_t dy;
	bool moved;          /* Motion bit 7: the deltas are valid     */
	bool lifted;         /* Motion bit 3                           */
	uint8_t op_mode;     /* 0 run, 1..3 rest                       */
	uint8_t observation;
	uint8_t squal;       /* valid features / 4; valid in run mode  */
	uint8_t rawdata_sum; /* upper byte of the 18-bit pixel sum     */
	uint8_t rawdata_max;
	uint8_t rawdata_min;
	uint16_t shutter;    /* 12 bits, internal clocks (~68 MHz)     */
	bool has_squal2;
	uint8_t squal2;
};

/** Decode a burst of @p len bytes (12, or 15 for SQUAL2; shorter ones
 *  leave the fields past them 0). */
void remappr_paw3395_decode(const uint8_t *burst, size_t len,
			    struct remappr_paw3395_motion *out);

/** §8.2 SQUAL: number of valid features = SQUAL x 4. */
uint16_t remappr_paw3395_features(uint8_t squal);

/** §8.2 RawData_Sum: average pixel = value x 1024 / 1296 (0..126). */
uint8_t remappr_paw3395_avg_rawdata(uint8_t rawdata_sum);

/** §8.2 Chip_Observation: a working chip reads 0xB7 or 0xBF. */
bool remappr_paw3395_observation_ok(uint8_t val);

/**
 * §8.2 Tdly_obs, the wait between clearing Chip_Observation and reading it:
 * the longest frame period (Rest3, REST3_PERIOD x 8 ms) plus 10 %.
 * @param rest3_period the REST3_PERIOD register (0 reads as 1).
 */
uint32_t remappr_paw3395_obs_delay_ms(uint8_t rest3_period);

/* ---- Rest modes (§7.6, §8.2 0x77..0x7E) ---------------------------------- */

/** Rest-mode timings in milliseconds. 0 leaves a field as the power-up
 *  setting and the operating mode left it. */
struct remappr_paw3395_rest {
	uint32_t run_downshift_ms;   /* run -> rest1              */
	uint32_t rest1_period_ms;    /* 1..255                    */
	uint32_t rest1_downshift_ms; /* rest1 -> rest2            */
	uint32_t rest2_period_ms;    /* 4..1020, 4 ms steps       */
	uint32_t rest2_downshift_ms; /* rest2 -> rest3            */
	uint32_t rest3_period_ms;    /* 8..2040, 8 ms steps       */
};

#define REMAPPR_PAW3395_REST_REGS 8U /* 0x77..0x7E */

/** The timings registers 0x77..0x7E hold (all ±10 %, §8.2). */
void remappr_paw3395_rest_decode(const uint8_t regs[REMAPPR_PAW3395_REST_REGS],
				 struct remappr_paw3395_rest *out);

/* ---- Lift cut-off (§7.4, §7.5) ------------------------------------------- */

enum remappr_paw3395_lift {
	REMAPPR_PAW3395_LIFT_1MM = 0,   /* universal, the power-up default */
	REMAPPR_PAW3395_LIFT_2MM,       /* universal                       */
	REMAPPR_PAW3395_LIFT_CALIBRATED, /* §7.5.2, from a calibration     */
	REMAPPR_PAW3395_LIFT_COUNT,
};

/** A lift cut-off calibration's result: §7.5.1 VarA, VarB, VarC. */
struct remappr_paw3395_lift_cal {
	uint8_t a;
	uint8_t b;
	uint8_t c;
};

/** §7.5.1.1: at least this many bursts while moving. */
#define REMAPPR_PAW3395_AID_SAMPLES 3000U

/** §7.5.1.1 firmware-aided calibration: sums of SQUAL, RawData_Sum and
 *  SQUAL2 over bursts taken while the mouse moves on the surface. */
struct remappr_paw3395_aid {
	uint32_t samples;
	uint32_t squal;
	uint32_t rawdata_sum;
	uint32_t squal2;
};

/** Count @p m when it moved, on the surface, with SQUAL2 (a 15-byte burst). */
void remappr_paw3395_aid_add(struct remappr_paw3395_aid *aid,
			     const struct remappr_paw3395_motion *m);

bool remappr_paw3395_aid_ready(const struct remappr_paw3395_aid *aid);

/**
 * §7.5.1.1 steps 2-4. When a unique surface is detected, @p cal becomes
 * 0x25 / 0x0C / 0x2D and this returns true; otherwise @p cal is left alone.
 * False too while fewer than AID_SAMPLES are in.
 */
bool remappr_paw3395_aid_apply(const struct remappr_paw3395_aid *aid,
			       struct remappr_paw3395_lift_cal *cal);

/* ---- Setup sequences built at run time ----------------------------------- */

/** How a board wants the sensor, past the power-up setting. */
struct remappr_paw3395_cfg {
	uint32_t cpi_x;
	uint32_t cpi_y;
	uint8_t mode;          /* enum remappr_paw3395_mode */
	uint8_t lift;          /* enum remappr_paw3395_lift */
	struct remappr_paw3395_lift_cal cal; /* LIFT_CALIBRATED */
	bool angle_snap;
	int8_t angle_tune;     /* degrees, -30..+30; 0 = off (§8.2 0x0577) */
	/* Mounting, flipped from the orientation the power-up setting leaves. */
	bool swap_xy;
	bool invert_x;
	bool invert_y;
	bool force_awake;      /* rest modes off (Performance AWAKE)        */
	bool rest_hold;        /* power SLEEP: rest modes on, whatever force_awake
				* and the mode say (MOTION still wakes us)  */
	bool motion_active_high; /* MOTION_CTRL MOT_Set                     */
	struct remappr_paw3395_rest rest;
};

#define REMAPPR_PAW3395_ANGLE_TUNE_MAX 30

/* Longest sequence the builders below write. */
#define REMAPPR_PAW3395_SETUP_MAX 64U
#define REMAPPR_PAW3395_CPI_STEPS 6U

/** A builder: writes the steps for one part of @p cfg into @p buf.
 *  @return the number written, or 0 when @p cap is too small (or @p cfg
 *  names an unknown mode or lift). */
typedef size_t (*remappr_paw3395_build_fn)(const struct remappr_paw3395_cfg *cfg,
					    struct remappr_paw3395_step *buf,
					    size_t cap);

/** Steps from a fresh power-up setting to @p cfg: clear latched motion
 *  (§6.1 step 7), then everything config_steps writes. */
size_t remappr_paw3395_setup_steps(const struct remappr_paw3395_cfg *cfg,
				   struct remappr_paw3395_step *buf, size_t cap);

/** All of @p cfg, in an order where later parts survive earlier ones: the
 *  mode table, rest timings, AWAKE, MOTION_CTRL, lift, angle snap, angle
 *  tune, mounting, resolution and ripple. Re-applying it is idempotent. */
size_t remappr_paw3395_config_steps(const struct remappr_paw3395_cfg *cfg,
				    struct remappr_paw3395_step *buf, size_t cap);

/** Resolution X and Y (clamped), applied, then ripple control on from
 *  RIPPLE_CPI up (on the larger axis), off below. CPI_STEPS steps. */
size_t remappr_paw3395_cpi_steps(const struct remappr_paw3395_cfg *cfg,
				 struct remappr_paw3395_step *buf, size_t cap);

/** Rest timings that are set (non-zero) in cfg->rest, as registers. A
 *  downshift whose period is 0 counts in the mode's own period (§7.3). */
size_t remappr_paw3395_rest_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap);

/** Performance AWAKE: set when forced or in corded gaming (whose table
 *  sets it), clear otherwise. One step. */
size_t remappr_paw3395_awake_steps(const struct remappr_paw3395_cfg *cfg,
				   struct remappr_paw3395_step *buf, size_t cap);

/** MOTION_CTRL: MOT_Set from the pin's polarity, RES_MOD separate X/Y. */
size_t remappr_paw3395_motion_ctrl_steps(const struct remappr_paw3395_cfg *cfg,
					 struct remappr_paw3395_step *buf,
					 size_t cap);

/** Lift cut-off: Lift_Config for 1 or 2 mm, or the §7.5.2 table (VarA..C
 *  as variables) for a calibration. Assumes none is in force. */
size_t remappr_paw3395_lift_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap);

/** As lift_steps, leaving a calibration first (§7.5.3) when one may be in
 *  force. */
size_t remappr_paw3395_lift_change_steps(const struct remappr_paw3395_cfg *cfg,
					 struct remappr_paw3395_step *buf,
					 size_t cap);

/** Angle snap on or off. One step. */
size_t remappr_paw3395_snap_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap);

/** Angle tune (bank 0x05): the angle, clamped to ±30°, and its enable. */
size_t remappr_paw3395_angle_tune_steps(const struct remappr_paw3395_cfg *cfg,
					struct remappr_paw3395_step *buf,
					size_t cap);

/** Axis_Control from the power-up orientation and the mounting flips,
 *  written absolutely (so re-applying never flips twice). One step. */
size_t remappr_paw3395_axis_steps(const struct remappr_paw3395_cfg *cfg,
				  struct remappr_paw3395_step *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PAW3395_PROTO_H_ */
