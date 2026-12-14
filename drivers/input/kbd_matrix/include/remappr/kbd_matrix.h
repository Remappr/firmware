// pattern-check: skip -- plain C API header, one function declaration, no class/interface design surface
/*
 * Remappr keyboard-matrix driver — runtime controls (§20).
 *
 * Extra knobs on the `remappr,kbd-matrix` input driver beyond the standard
 * Zephyr input API: runtime debounce and poll period, so an app-pushed config
 * blob can tune the scan without a reflash (the devicetree values are only the
 * boot defaults, and a 0 restores them).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_KBD_MATRIX_H_
#define REMAPPR_KBD_MATRIX_H_

#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Retune the matrix scan debounce at runtime.
 *
 * Values are rounded up to whole poll periods (minimum one tick) exactly like
 * the devicetree `debounce-press-ms` / `debounce-release-ms` boot defaults.
 * A zero restores that side's devicetree default, so applying a config that
 * carries no override undoes an earlier config's tuning rather than keeping it.
 * Re-applying the values already in force is a silent no-op.
 *
 * Safe to call while the scan is running: the tick counts are single-byte
 * state consumed once per poll, and an in-flight per-key debounce counter is
 * at worst compared against the new threshold one poll early/late.
 *
 * @param dev        A `remappr,kbd-matrix` device.
 * @param press_ms   New press debounce in ms, 0 = devicetree default.
 * @param release_ms New release debounce in ms, 0 = devicetree default.
 *
 * @retval 0        on success
 * @retval -ENODEV  when @p dev is not ready
 */
int remappr_kbd_matrix_set_debounce(const struct device *dev,
				    uint16_t press_ms, uint16_t release_ms);

/**
 * Retune the matrix scan poll period at runtime (§20).
 *
 * Reschedules the scan work to @p period_ms and requantizes the debounce tick
 * counts so the wall-clock press/release debounce windows are preserved across
 * the cadence change (the devicetree `poll-period-ms` is only the boot default).
 * Re-applying the period already in force is a silent no-op (no reschedule).
 *
 * Safe to call while the scan is running (see set_debounce for the race notes).
 *
 * @param dev        A `remappr,kbd-matrix` device.
 * @param period_ms  New poll period in ms, 0 = devicetree default.
 *
 * @retval 0        on success
 * @retval -ENODEV  when @p dev is not ready
 */
int remappr_kbd_matrix_set_poll_period(const struct device *dev,
				       uint16_t period_ms);

/** The scan timing in force, in ms (the windows as set, before rounding to
 *  whole poll periods). */
struct remappr_kbd_matrix_timing {
	uint16_t poll_period_ms;
	uint16_t press_ms;
	uint16_t release_ms;
	uint16_t sleep_poll_ms; /* scan period while the device sleeps */
	bool eager_press;       /* press on the first active read          */
};

/** How a press is debounced. */
enum remappr_kbd_press_mode {
	REMAPPR_KBD_PRESS_DEFAULT = 0, /* the devicetree debounce-press-mode */
	REMAPPR_KBD_PRESS_EAGER = 1,   /* report on the first active read  */
	REMAPPR_KBD_PRESS_DEFER = 2,   /* report after press_ms of active  */
};

/**
 * Choose eager or deferred press debounce at runtime (DEFAULT restores the
 * devicetree mode). In eager mode press_ms is not used; release_ms still is.
 *
 * @retval 0 on success, -EINVAL for an unknown mode, -ENODEV when @p dev is
 *         not ready
 */
int remappr_kbd_matrix_set_press_mode(const struct device *dev,
				      enum remappr_kbd_press_mode mode);

/**
 * Read the scan timing in force (§20): the devicetree defaults until a
 * set_*() retunes them.
 *
 * @retval 0        on success
 * @retval -ENODEV  when @p dev is not ready
 */
int remappr_kbd_matrix_get_timing(const struct device *dev,
				  struct remappr_kbd_matrix_timing *out);

/**
 * Scan period while the device sleeps (0 = the devicetree default).
 * @retval 0 on success, -ENODEV when @p dev is not ready
 */
int remappr_kbd_matrix_set_sleep_poll(const struct device *dev, uint16_t period_ms);

/**
 * Power SLEEP on (true) or off. Asleep the matrix scans at its sleep period;
 * the first change it sees brings the normal period back by itself, so the
 * waking key is debounced at full speed (it also reaches the input subsystem,
 * which wakes the rest of the device).
 * @retval 0 on success, -ENODEV when @p dev is not ready
 */
int remappr_kbd_matrix_set_sleep(const struct device *dev, bool sleep);

/** A matrix's pins for power off: its sense lines wake the device (a key
 *  joins a sense line to a drive line), its drive lines are held active. */
struct remappr_kbd_matrix_off_pins {
	const struct gpio_dt_spec *sense;
	uint8_t num_sense;
	const struct gpio_dt_spec *drive;
	uint8_t num_drive;
};

/** The matrix's power-off pins (no side effects). */
int remappr_kbd_matrix_off_pins(const struct device *dev, struct remappr_kbd_matrix_off_pins *out);

/** Power off is next: stop scanning. @return -EBUSY (scanning again) while a
 *  key is down or mid-debounce. */
int remappr_kbd_matrix_prepare_off(const struct device *dev);

/** The power off after prepare_off did not happen: scan again. */
void remappr_kbd_matrix_cancel_off(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_KBD_MATRIX_H_ */
