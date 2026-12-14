/*
 * Run-time interface of the PAW3395 input driver (drivers/input/paw3395/remappr_paw3395.c,
 * docs/plans/paw3395-driver-plan.md): every setting and procedure of the
 * PAW3395DM-T6QU datasheet v0.8, behind one device.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * Settings (set_*) may be called at any time from a thread: before the sensor
 * is up they are kept and applied once it is; while it runs they take effect
 * before the call returns. Procedures (sample, observe, grab, lift
 * calibration, register access) need a running sensor and return -EAGAIN
 * otherwise. While a lift calibration is between start and stop, everything
 * but its stop returns -EBUSY. All return -ENODEV for a device that is not
 * ready, or a negative bus error.
 */
// pattern-check: skip prototypes of one driver's runtime interface, no GoF abstraction
#ifndef REMAPPR_PAW3395_H_
#define REMAPPR_PAW3395_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>

#include <remappr/paw3395_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- state ------------------------------------------------------------------ */

/** True once the power-up setting has loaded and motion is reported. */
bool remappr_paw3395_is_running(const struct device *dev);

/** The settings in force (or to be applied once the sensor is up). */
int remappr_paw3395_get_config(const struct device *dev,
			       struct remappr_paw3395_cfg *out);

/** Product_ID and Revision_ID as read at the last power-up (0 before). */
int remappr_paw3395_get_ids(const struct device *dev, uint8_t *product,
			    uint8_t *revision);

/** What the driver has seen: the last burst, decoded, and counters. */
struct remappr_paw3395_stats {
	struct remappr_paw3395_motion last;
	uint32_t samples; /* bursts (or register reads) taken     */
	uint32_t reports; /* of those, reported as motion          */
	uint32_t lifted;  /* of those, dropped: off the surface    */
	uint32_t errors;  /* bus errors while reading motion       */
	uint32_t resets;  /* power-ups after the first (wake, recovery) */
};

int remappr_paw3395_get_stats(const struct device *dev,
			      struct remappr_paw3395_stats *out);

/* ---- settings (§7.3, §7.4, §7.6, §8.2) -------------------------------------- */

/**
 * Resolution in counts per inch, both axes, clamped to 50..26000 and rounded
 * down to a 50 step. Ripple control follows (on from 9000).
 */
int remappr_paw3395_set_cpi(const struct device *dev, uint32_t cpi);

/** Resolution per axis (RES_MOD separate X/Y); ripple follows the faster. */
int remappr_paw3395_set_cpi_xy(const struct device *dev, uint32_t cpi_x,
			       uint32_t cpi_y);

/** §7.3 operating mode. Re-applies rest timings, AWAKE and the lift after
 *  the mode table, which overwrites some of them. */
int remappr_paw3395_set_mode(const struct device *dev,
			     enum remappr_paw3395_mode mode);

/**
 * §7.4 universal lift cut-off (1 or 2 mm), or §7.5.2 a calibration's result
 * (@p cal, from remappr_paw3395_lift_cal_stop() or one kept from an earlier
 * run; ignored otherwise). Leaving a calibration runs §7.5.3 first.
 * @return -EINVAL for an unknown @p lift, or CALIBRATED without @p cal.
 */
int remappr_paw3395_set_lift(const struct device *dev,
			     enum remappr_paw3395_lift lift,
			     const struct remappr_paw3395_lift_cal *cal);

int remappr_paw3395_set_angle_snap(const struct device *dev, bool on);

/** Angle tune in degrees, -30..+30 (clamped); 0 turns it off. */
int remappr_paw3395_set_angle_tune(const struct device *dev, int8_t degrees);

/** Mounting, flipped from the orientation the power-up setting leaves. */
int remappr_paw3395_set_axis(const struct device *dev, bool swap_xy,
			     bool invert_x, bool invert_y);

/** Performance AWAKE: true keeps the sensor in run mode (rest modes off).
 *  Corded gaming keeps it on whatever this says. */
int remappr_paw3395_set_awake(const struct device *dev, bool awake);

/** Power SLEEP: true lets the rest modes run whatever "awake" or the mode say,
 *  with MOTION still armed so a move wakes the device; false restores them. */
int remappr_paw3395_set_rest_hold(const struct device *dev, bool hold);

/** §7.6 rest timings; a 0 field leaves that timing as it is. */
int remappr_paw3395_set_rest(const struct device *dev,
			     const struct remappr_paw3395_rest *rest);

/** The rest timings the sensor holds now (registers 0x77..0x7E, decoded). */
int remappr_paw3395_get_rest(const struct device *dev,
			     struct remappr_paw3395_rest *out);

/**
 * Read motion at most once per @p period_us (the report period), so a held
 * MOTION line yields one sample per report and the sensor sums the rest.
 * 0 restores CONFIG_REMAPPR_PAW3395_INPUT_PERIOD_US.
 */
int remappr_paw3395_set_period_us(const struct device *dev, uint32_t period_us);

/* ---- procedures -------------------------------------------------------------- */

/**
 * Take one motion read now (burst, or the register procedure) and return it;
 * its motion is reported as input like any other. SQUAL and RawData_Sum mean
 * most in run mode (§8.2): see set_awake.
 */
int remappr_paw3395_sample(const struct device *dev,
			   struct remappr_paw3395_motion *out);

/**
 * §8.2 Chip_Observation health check: clear it, wait Tdly_obs (Rest3 period
 * + 10 %, about 555 ms by default; sleeps the caller), read it.
 * @param val the value read, when not NULL.
 * @return 0 when it reads 0xB7 or 0xBF, -EIO otherwise.
 */
int remappr_paw3395_observe(const struct device *dev, uint8_t *val);

/** The device powers off next: read what is pending so MOTION lets go and
 *  stop reading; the rest modes stay. @return 0, -EBUSY when the mouse is
 *  moving now, -EAGAIN when not running. */
int remappr_paw3395_prepare_off(const struct device *dev);

/** The power off after prepare_off did not happen: read motion again. */
void remappr_paw3395_cancel_off(const struct device *dev);

/** The MOTION line (active = motion), the sensor's wake from power off. */
const struct gpio_dt_spec *remappr_paw3395_motion_pin(const struct device *dev);

/** §7.2: enter shutdown (about 4 uA). Motion stops; only wake may follow. */
int remappr_paw3395_shutdown(const struct device *dev);

/** Leave shutdown: the power-up sequence from step 2, then the settings in
 *  force. Returns at once; is_running() turns true when done.
 *  @return -EALREADY when not shut down. */
int remappr_paw3395_wake(const struct device *dev);

/**
 * §7.1 RawData output: one 36 x 36 frame of 7-bit pixels into @p px, row by
 * row as the datasheet's map (Figure 17). The mouse must stay still. Motion
 * is paused for the grab (about 30 ms).
 * @return -ETIMEDOUT when the sensor never offers a pixel.
 */
int remappr_paw3395_grab_frame(const struct device *dev,
			       uint8_t px[REMAPPR_PAW3395_FRAME_PIXELS]);

/**
 * §7.5.1 manual lift cut-off calibration, step 3: begin. The mouse must sit
 * on the surface; motion reports stop until lift_cal_stop.
 */
int remappr_paw3395_lift_cal_start(const struct device *dev);

/**
 * §7.5.1 steps 5-7: end, after the user moved the mouse over > 20 inches.
 * @param out the result (VarA..VarC) on success; apply it with set_lift.
 * @return 0 when it passed, -EAGAIN when it failed (the sensor is back on
 *         the universal 1 mm setting; start again), -EALREADY when none ran.
 */
int remappr_paw3395_lift_cal_stop(const struct device *dev,
				  struct remappr_paw3395_lift_cal *out);

/**
 * §7.5.1.1 firmware-aided calibration (optional): from now, take 15-byte
 * bursts and average SQUAL, RawData_Sum and SQUAL2 over 3000 taken while the
 * mouse moves on the surface, starting from @p cal.
 */
int remappr_paw3395_lift_cal_aid(const struct device *dev,
				 const struct remappr_paw3395_lift_cal *cal);

/**
 * The aided calibration's outcome.
 * @param out the result, possibly the unique-surface values, once done.
 * @param samples bursts counted so far, when not NULL.
 * @return 0 when done, -EBUSY while counting, -ENODATA when none ran.
 */
int remappr_paw3395_lift_cal_aid_result(const struct device *dev,
					struct remappr_paw3395_lift_cal *out,
					uint32_t *samples);

/**
 * Read one register; @p addr is a register (0x00..0x7F) or a banked one,
 * REMAPPR_PAW3395_ADDR(bank, reg), selected and deselected around the read.
 * @return -EINVAL for a register above 0x7F.
 */
int remappr_paw3395_reg_read(const struct device *dev, uint16_t addr,
			     uint8_t *val);

/** Write one register, as reg_read. The bank register itself is refused
 *  (-EINVAL): name the bank in @p addr instead. */
int remappr_paw3395_reg_write(const struct device *dev, uint16_t addr,
			      uint8_t val);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PAW3395_H_ */
