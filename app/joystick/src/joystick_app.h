/*
 * Remappr joystick — the pieces of the joystick image (input-layout plan §4):
 * which devicetree input is which (joystick_inputs.c), what the config and the
 * app set (joystick_config.c), the unit's calibration (joystick_cal.c), the
 * control transports (joystick_control.c) and the report loop that owns the
 * live state (main.c).
 *
 * Everything runs on the report loop: init, the control poll and the COMMIT it
 * may carry, so nothing here needs locking.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — module-function header for the joystick image, mirroring app/mouse/src/mouse_config.h

#ifndef REMAPPR_JOYSTICK_APP_H_
#define REMAPPR_JOYSTICK_APP_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>

#include <remappr/action.h>
#include <remappr/control.h>
#include <remappr/joystick.h>

/** Binding positions a config may bind (TBL_ACTION_BINDING): every gamepad
 *  button plus a d-pad and some spare. */
#define JOYSTICK_POSITIONS_MAX 40U

/* ---- joystick_inputs.c: the board's inputs ------------------------------- */

/** Analog inputs the board declares (analog-axis children, in order). */
uint8_t joystick_input_count(void);

/** The analog input @p dev reports as @p abs_code, or -1. */
int joystick_axis_input(const struct device *dev, uint16_t abs_code);

/** The binding position of button code @p code (gpio-keys order), or -1. */
int joystick_key_position(uint16_t code);

/** The hat direction of d-pad code @p code (0 up, 2 right, 4 down, 6 left),
 *  or -1 for any other code. */
int joystick_dpad_dir(uint16_t code);

/** The board's default calibration of analog input @p input: the driver's
 *  output range with the centre halfway. */
struct remappr_joy_cal joystick_default_cal(uint8_t input);

/* ---- joystick_config.c: what the config and the app set ------------------ */

/** Load the stored config (or the defaults), the calibration and wire the
 *  JOYSTICK verbs. Call after the control interface is registered. */
int joystick_config_init(void);

/** What analog input @p input does: the config's entry with any live tweak. */
const struct remappr_joy_axis_cfg *joystick_axis_cfg(uint8_t input);

/** Input @p input and its partner (input ^ 1) are a radial stick: both flagged
 *  REMAPPR_JOY_AXIS_FLAG_RADIAL. */
bool joystick_radial_pair(uint8_t input);

/** The config's hat ways (4 or 8). */
uint8_t joystick_hat_ways(void);

/** The action the config binds to position @p position, or NULL: the default
 *  (remappr_joy_default_action) applies. */
const struct remappr_action *joystick_binding(uint16_t position);

/** Changes whenever an axis config or a calibration does. */
uint32_t joystick_config_generation(void);

/** Changes with each config applied (a COMMIT), so held inputs are released. */
uint32_t joystick_config_applied(void);

/** Tell the config a calibration changed (joystick_cal.c). */
void joystick_config_touch(void);

/** Serve at most one pending control request. Non-blocking. */
void joystick_control_poll(void);

/* ---- joystick_cal.c: the unit's calibration ------------------------------ */

/** Load the stored calibration (or the board defaults). */
void joystick_cal_init(void);

/** The calibration analog input @p input is read with. */
const struct remappr_joy_cal *joystick_cal(uint8_t input);

/** REMAPPR_JOY_CAL_FLAG_* of input @p input (GET_AXIS_CONFIG). */
uint8_t joystick_cal_flags(uint8_t input);

/** A raw sample of @p input, for a capture in progress. */
void joystick_cal_sample(uint8_t input, int16_t raw);

/** Let the captures in progress see time pass: the ADC driver reports only
 *  changes, so a stick held still sends nothing. Call it every loop. */
void joystick_cal_tick(void);

/** One CALIBRATE step on @p axis (an input, or REMAPPR_JOY_CAL_ALL_AXES).
 *  0, -EINVAL (input or step out of range), -EAGAIN (the step does not fit
 *  the capture, or there is nothing to undo), or a store error. */
int joystick_cal_step(uint8_t axis, uint8_t step);

/** The deadzones each input's finished capture suggests (0xFF where it has
 *  none: never finished, or begun again since). For the FINISH reply. */
void joystick_cal_suggest(struct remappr_control_joy_suggest *out);

/* ---- main.c: the live state ---------------------------------------------- */

/** The last raw count of analog input @p input (before the noise filter). */
int16_t joystick_raw(uint8_t input);

/** The live state for GET_AXIS_STATE. */
void joystick_state(struct remappr_control_joy_state *out);

#endif /* REMAPPR_JOYSTICK_APP_H_ */
