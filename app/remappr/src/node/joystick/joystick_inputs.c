/*
 * Remappr joystick — which devicetree button is which (input-layout plan §4).
 * The analog inputs are the AXES part's (<remappr/part_axes.h>).
 *
 *   - A button's binding position is its place among the gpio-keys children
 *     (every gpio-keys node, in devicetree order), after the positions of the
 *     node's other functions (node_counts.h). The d-pad codes move the
 *     hat by default; every other button reports position + 1.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — d-pad codes map to hat directions through a const table; devicetree builds the key table

#include <zephyr/devicetree.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/sys/util.h>

#include "joystick_app.h"
#include "node_counts.h"

/* 0 for a child that is not the joystick's. */
#define KEY_CODE(child)                                                                            \
	(JOYSTICK_CODE(DT_PROP(child, zephyr_code)) ? DT_PROP(child, zephyr_code) : 0),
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

int joystick_key_position(uint16_t code)
{
	int pos = NODE_GAMEPAD_BASE;

	for (size_t i = 0; i < KEY_COUNT; i++) {
		if (key_codes[i] == code) {
			return pos;
		}
		pos += JOYSTICK_CODE(key_codes[i]) ? 1 : 0;
	}
	return -1;
}

uint16_t joystick_key_code(uint16_t button)
{
	for (size_t i = 0; i < KEY_COUNT; i++) {
		if (JOYSTICK_CODE(key_codes[i]) && button-- == 0U) {
			return key_codes[i];
		}
	}
	return 0U;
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
