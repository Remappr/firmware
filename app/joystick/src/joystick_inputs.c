/*
 * Remappr joystick — which devicetree input is which (input-layout plan §4).
 *
 *   - Analog input i is the i-th child of the board's analog-axis node(s);
 *     the driver passes raw counts through, and its output range is the
 *     default calibration.
 *   - A button's binding position is its place among the gpio-keys children
 *     (every gpio-keys node, in devicetree order). The d-pad codes move the
 *     hat by default; every other button reports position + 1.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: Dispatch Map (Tier 0) — applied — d-pad codes map to hat directions through a const table; devicetree builds the key and axis tables

#include <zephyr/devicetree.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/sys/util.h>

#include "joystick_app.h"

struct axis_def {
	const struct device *dev;
	uint16_t code;
	int16_t min;
	int16_t max;
};

#define AXIS_DEF(child)                                                        \
	{                                                                      \
		.dev = DEVICE_DT_GET(DT_PARENT(child)),                        \
		.code = DT_PROP(child, zephyr_axis),                           \
		.min = DT_PROP(child, out_min),                                \
		.max = DT_PROP(child, out_max),                                \
	},
#define AXES_OF(node) DT_FOREACH_CHILD_STATUS_OKAY(node, AXIS_DEF)

#if DT_HAS_COMPAT_STATUS_OKAY(analog_axis)
static const struct axis_def axes[] = {DT_FOREACH_STATUS_OKAY(analog_axis, AXES_OF)};
#define AXIS_COUNT MIN(ARRAY_SIZE(axes), REMAPPR_JOY_INPUTS_MAX)
#else
static const struct axis_def axes[1];
#define AXIS_COUNT 0U
#endif

#define KEY_CODE(child) DT_PROP(child, zephyr_code),
#define KEYS_OF(node)   DT_FOREACH_CHILD_STATUS_OKAY(node, KEY_CODE)

#if DT_HAS_COMPAT_STATUS_OKAY(gpio_keys)
static const uint16_t key_codes[] = {DT_FOREACH_STATUS_OKAY(gpio_keys, KEYS_OF)};
#define KEY_COUNT ARRAY_SIZE(key_codes)
#else
static const uint16_t key_codes[1];
#define KEY_COUNT 0U
#endif

static const struct {
	uint16_t code;
	uint8_t dir;
} dpad[] = {
	{INPUT_BTN_DPAD_UP, 0},
	{INPUT_BTN_DPAD_RIGHT, 2},
	{INPUT_BTN_DPAD_DOWN, 4},
	{INPUT_BTN_DPAD_LEFT, 6},
};

uint8_t joystick_input_count(void)
{
	return (uint8_t)AXIS_COUNT;
}

int joystick_axis_input(const struct device *dev, uint16_t abs_code)
{
	for (uint8_t i = 0; i < AXIS_COUNT; i++) {
		if (axes[i].dev == dev && axes[i].code == abs_code) {
			return i;
		}
	}
	return -1;
}

int joystick_key_position(uint16_t code)
{
	for (size_t i = 0; i < KEY_COUNT; i++) {
		if (key_codes[i] == code) {
			return (int)i;
		}
	}
	return -1;
}

int joystick_dpad_dir(uint16_t code)
{
	for (size_t i = 0; i < ARRAY_SIZE(dpad); i++) {
		if (dpad[i].code == code) {
			return dpad[i].dir;
		}
	}
	return -1;
}

struct remappr_joy_cal joystick_default_cal(uint8_t input)
{
	struct remappr_joy_cal cal = {.min = 0, .centre = 2048, .max = 4095};

	if (input < AXIS_COUNT) {
		cal.min = axes[input].min;
		cal.max = axes[input].max;
		cal.centre = (int16_t)(((int32_t)cal.min + cal.max) / 2);
	}
	return cal;
}
