/*
 * The one position space of a node (docs/plans/universal-device-model.md §3.1): the
 * matrix, the keymap's off-matrix keys, a pointer's buttons, the extra keys, then a
 * gamepad's buttons. A
 * stored keymap names these numbers, so on a node with one function they are the ones
 * it always had. Built into a test of each function and of the composite, which
 * declares the suite (twister looks for it in the test's own sources).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/ztest.h>

#include <dt-bindings/remappr/layout.h>

#include "node_counts.h"
#include "node_input.h"

static const uint16_t codes[] = {
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	REMAPPR_KB_POS_BASE + 0, REMAPPR_KB_POS_BASE + 1, REMAPPR_KB_POS_BASE + 2,
	REMAPPR_KB_POS_BASE + 3, REMAPPR_KB_POS_BASE + 4, REMAPPR_KB_POS_BASE + 5,
	REMAPPR_KB_POS_BASE + 6, REMAPPR_KB_POS_BASE + 7, REMAPPR_KB_POS_BASE + 8,
	REMAPPR_KB_POS_BASE + 9, REMAPPR_KB_POS_BASE + 10, REMAPPR_KB_POS_BASE + 11,
	REMAPPR_KB_POS_BASE + 12, REMAPPR_KB_POS_BASE + 13, REMAPPR_KB_POS_BASE + 14,
	REMAPPR_KB_POS_BASE + 15, INPUT_KEY_F13,
#endif
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	INPUT_BTN_LEFT, INPUT_BTN_RIGHT, INPUT_BTN_MIDDLE, INPUT_BTN_BACK, INPUT_BTN_FORWARD,
	INPUT_BTN_SIDE, INPUT_BTN_EXTRA, INPUT_BTN_TASK,
#endif
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK) && !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	INPUT_BTN_SOUTH, INPUT_BTN_EAST, INPUT_BTN_NORTH, INPUT_BTN_WEST, INPUT_BTN_TL,
	INPUT_BTN_TR, INPUT_BTN_SELECT, INPUT_BTN_START,
#endif
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD) && defined(CONFIG_REMAPPR_NODE_MOUSE)
	INPUT_KEY_F14,
#endif
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD) && defined(CONFIG_REMAPPR_NODE_JOYSTICK)
	INPUT_BTN_SOUTH, INPUT_BTN_EAST, INPUT_BTN_DPAD_UP, INPUT_BTN_DPAD_DOWN,
	INPUT_BTN_DPAD_LEFT, INPUT_BTN_DPAD_RIGHT,
#endif
};

ZTEST(node_positions, test_numbers)
{
	for (size_t i = 0; i < ARRAY_SIZE(codes); i++) {
		zassert_equal(node_input_position(codes[i]), (int)i, "code 0x%x is position %d",
			      codes[i], node_input_position(codes[i]));
	}
	zassert_equal(node_input_position(INPUT_KEY_F24), -1);
	if (!IS_ENABLED(CONFIG_REMAPPR_NODE_JOYSTICK) ||
	    IS_ENABLED(CONFIG_REMAPPR_NODE_KEYBOARD)) { /* a joystick's count has spare places */
		zassert_equal(NODE_POSITIONS, ARRAY_SIZE(codes));
	}
}
