/*
 * Remappr joystick — the pieces of the joystick image (input-layout plan §4):
 * which devicetree button is which (joystick_inputs.c), what the config and
 * the app set (joystick_config.c), the older CALIBRATE verb and calibration
 * store over the AXES part (joystick_cal.c) and the report loop that owns the
 * live state (main.c). The control transports are the shared device runtime's
 * (remappr/device_runtime.h).
 *
 * The analog inputs are the AXES part's (<remappr/part_axes.h>): it owns each
 * input's calibration, noise filter and shaping; the joystick decides only
 * which report axis an input drives.
 *
 * Everything runs on the report loop: init, the control poll and the COMMIT it
 * may carry, so nothing here needs locking.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — module-function header for the joystick image, mirroring app/mouse/src/mouse_config.h

#ifndef REMAPPR_JOYSTICK_APP_H_
#define REMAPPR_JOYSTICK_APP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/sys/util.h>

#include <remappr/action.h>
#include <remappr/control.h>
#include <remappr/joystick.h>
#include <remappr/part_axes.h>

/* ---- joystick_inputs.c: the board's inputs ------------------------------- */

/** Analog inputs the board declares (every AXES part's channels, in order). */
static inline uint8_t joystick_input_count(void)
{
	return remappr_axes_count();
}

/** The code of button @p button (its gpio-keys code), 0 past the last. */
uint16_t joystick_key_code(uint16_t button);

/** The binding position of the button with code @p code, or -1. */
int joystick_key_position(uint16_t code);

/** A gpio-keys child that is a button of the joystick: every one on a joystick. In a
 *  node that is a keyboard too the others are keys and mouse buttons, so only the
 *  gamepad codes (INPUT_BTN_SOUTH.. and the d-pad) are. */
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
#define JOYSTICK_CODE(code)                                                                        \
	(((code) >= INPUT_BTN_SOUTH && (code) <= INPUT_BTN_THUMBR) ||                              \
	 ((code) >= INPUT_BTN_DPAD_UP && (code) <= INPUT_BTN_DPAD_RIGHT))
#else
#define JOYSTICK_CODE(code) 1
#endif

/** Buttons the board declares. */
#define JOYSTICK_KEY_OF(child) +(JOYSTICK_CODE(DT_PROP(child, zephyr_code)) ? 1 : 0)
#define JOYSTICK_KEYS_OF(node) DT_FOREACH_CHILD_STATUS_OKAY(node, JOYSTICK_KEY_OF)
#define JOYSTICK_KEY_COUNT     (0 DT_FOREACH_STATUS_OKAY(gpio_keys, JOYSTICK_KEYS_OF))

/** Binding positions a config may bind (TBL_ACTION_BINDING): one per button
 *  the board declares, sized from the devicetree (invariant 1 of
 *  docs/plans/universal-device-model.md); at least one, since 0 would mean "any
 *  position" to the shared table check. */
#define JOYSTICK_POSITIONS_MAX MAX(JOYSTICK_KEY_COUNT, 1U)

/** The hat direction of d-pad code @p code (0 up, 2 right, 4 down, 6 left),
 *  or -1 for any other code. */
int joystick_dpad_dir(uint16_t code);


/* ---- joystick_config.c: what the config and the app set ------------------ */

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* else the keyboard's */
/** The boot path's config-load hook (remappr/boot.h): open the store (the
 *  board's stick layout first) and hand back the active config, or -ENOENT. */
int joystick_config_boot_load(const uint8_t **blob, size_t *len);
#endif

/** Load the stored config (or the defaults), the calibration and wire the
 *  JOYSTICK verbs. Call after the control interface is registered.
 *  In a node that is a keyboard too: only the board's stick layout, to call before the
 *  keyboard opens the store; the config reaches the joystick as a config consumer. */
int joystick_config_init(void);

/** The report axis analog input @p input drives (REMAPPR_JOY_AXIS_OFF for
 *  none): the config's, with any live SET_AXIS_MAP. */
uint8_t joystick_out_axis(uint8_t input);

/** The config's hat ways (4 or 8). */
uint8_t joystick_hat_ways(void);

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/** The action the config binds to position @p position, or NULL: the default
 *  (remappr_joy_default_action) applies. */
const struct remappr_action *joystick_binding(uint16_t position);
#endif

/** Changes whenever an axis config or a calibration does. */
uint32_t joystick_config_generation(void);

/** Changes with each config applied (a COMMIT), so held inputs are released. */
uint32_t joystick_config_applied(void);

/* ---- joystick_cal.c: the older calibration verb and store ---------------- */

/** Move a calibration the joystick stored itself (remappr/joy/cal) to the
 *  AXES part, once. Call after the parts settled. */
void joystick_cal_migrate(void);

/** One CALIBRATE step on @p axis (an input, or REMAPPR_JOY_CAL_ALL_AXES), as
 *  the AXES part's calibration procedure. 0, -EINVAL (input or step out of
 *  range), or the procedure's error (a step out of turn, nothing to undo). */
int joystick_cal_step(uint8_t axis, uint8_t step);

/** The deadzones each input's finished calibration suggests (0xFF where it
 *  has none). For the FINISH reply. */
void joystick_cal_suggest(struct remappr_control_joy_suggest *out);

/* ---- main.c: the live state ---------------------------------------------- */

/** One edge of a resolved GAMEPAD_* action, of any position of the node. */
void joystick_action(const struct remappr_output_descriptor *d);

/** The live state for GET_AXIS_STATE. */
void joystick_state(struct remappr_control_joy_state *out);

#endif /* REMAPPR_JOYSTICK_APP_H_ */
