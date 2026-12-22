/*
 * Role manager unit tests (§5/§29, Phase D): the pure resolver maps board caps +
 * a declared personality + hints onto {role, personality, enabled-module mask},
 * falling back to a safe default when the board cannot honor the personality.
 * The pure bridges to the frozen radio/node-role enums are exercised too.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/role_mgr.h>
#include <remappr/capabilities.h>
#include <remappr/node_election.h>
#include <remappr/radio_proto.h>
#include <zephyr/ztest.h>

/* A board with every capability a node could want. */
#define FULL_CAPS                                                              \
	(REMAPPR_CAP_USB_HID | REMAPPR_CAP_MATRIX | REMAPPR_CAP_RGB |          \
	 REMAPPR_CAP_LEDS | REMAPPR_CAP_DISPLAY | REMAPPR_CAP_HAPTIC |         \
	 REMAPPR_CAP_POINTER)

/* ---- resolution --------------------------------------------------------- */

ZTEST(role_mgr, test_keyboard_full_board_enables_all_defaults)
{
	struct remappr_role_input in = {
		.board = {.bits = FULL_CAPS},
		.declared = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_OK);
	zassert_false(out.fallback);
	zassert_equal(out.role, REMAPPR_ROLE_NODE);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	/* Keyboard defaults are RGB|LEDS|DISPLAY|HAPTIC; the board has them all. */
	zassert_equal(out.enabled_modules,
		      (uint32_t)(REMAPPR_CAP_RGB | REMAPPR_CAP_LEDS |
				 REMAPPR_CAP_DISPLAY | REMAPPR_CAP_HAPTIC));
	zassert_equal(out.node_role_mask,
		      (uint32_t)(REMAPPR_ROLE_STANDALONE_MAIN | REMAPPR_ROLE_USB_OUTPUT));
}

ZTEST(role_mgr, test_modules_trimmed_to_board)
{
	/* Only USB + RGB present: the other default modules are trimmed away. */
	struct remappr_role_input in = {
		.board = {.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_RGB},
		.declared = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_OK);
	zassert_false(out.fallback);
	zassert_equal(out.enabled_modules, (uint32_t)REMAPPR_CAP_RGB);
}

ZTEST(role_mgr, test_requested_modules_override_default)
{
	/* Config explicitly requests only LEDS; RGB (a default) is not requested
	 * and stays off even though the board has it. */
	struct remappr_role_input in = {
		.board = {.bits = FULL_CAPS},
		.declared = REMAPPR_PERSONALITY_KEYBOARD_NODE,
		.requested_modules = REMAPPR_CAP_LEDS,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_OK);
	zassert_equal(out.enabled_modules, (uint32_t)REMAPPR_CAP_LEDS);
}

ZTEST(role_mgr, test_unknown_personality_is_safe_default)
{
	struct remappr_role_input in = {
		.board = {.bits = FULL_CAPS},
		.declared = REMAPPR_PERSONALITY_UNKNOWN,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_ERR_PERSONALITY);
	zassert_true(out.fallback);
	zassert_equal(out.role, REMAPPR_ROLE_NODE);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_equal(out.enabled_modules, 0U);
}

ZTEST(role_mgr, test_mouse_without_pointer_falls_back)
{
	struct remappr_role_input in = {
		.board = {.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_RGB},
		.declared = REMAPPR_PERSONALITY_MOUSE_NODE,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_ERR_CAPABILITY);
	zassert_true(out.fallback);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_equal(out.enabled_modules, 0U);
}

ZTEST(role_mgr, test_mouse_with_pointer_resolves)
{
	struct remappr_role_input in = {
		.board = {.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_POINTER |
				  REMAPPR_CAP_LEDS},
		.declared = REMAPPR_PERSONALITY_MOUSE_NODE,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_OK);
	zassert_false(out.fallback);
	zassert_equal(out.role, REMAPPR_ROLE_NODE);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_MOUSE_NODE);
	/* Trimmed to the one optional module the board has. */
	zassert_equal(out.enabled_modules, (uint32_t)REMAPPR_CAP_LEDS);
}

/* Every node starts every optional module the board has: a mouse or joystick
 * with a display and haptics gets them, as a keyboard does. */
ZTEST(role_mgr, test_personality_does_not_limit_modules)
{
	static const enum remappr_personality nodes[] = {
		REMAPPR_PERSONALITY_KEYBOARD_NODE, REMAPPR_PERSONALITY_MOUSE_NODE,
		REMAPPR_PERSONALITY_JOYSTICK_NODE};
	static const uint32_t optional[] = {REMAPPR_CAP_RGB, REMAPPR_CAP_LEDS,
					    REMAPPR_CAP_DISPLAY, REMAPPR_CAP_HAPTIC};

	for (size_t n = 0; n < ARRAY_SIZE(nodes); n++) {
		for (uint32_t mix = 0; mix < BIT(ARRAY_SIZE(optional)); mix++) {
			struct remappr_role_input in = {
				.board = {.bits = REMAPPR_CAP_POINTER | REMAPPR_CAP_BUTTONS},
				.declared = nodes[n],
			};
			struct remappr_role_output out;
			uint32_t want = 0U;

			for (size_t i = 0; i < ARRAY_SIZE(optional); i++) {
				want |= (mix & BIT(i)) ? optional[i] : 0U;
			}
			in.board.bits |= want;
			zassert_equal(remappr_role_resolve(&in, &out), REMAPPR_ROLE_OK);
			zassert_equal(out.enabled_modules, want, "personality %d mix 0x%x",
				      nodes[n], mix);
		}
	}
}

/* A joystick is buttons, axes or both (input-layout plan §4): either cap
 * alone is enough, neither falls back. */
ZTEST(role_mgr, test_joystick_needs_buttons_or_axes)
{
	struct remappr_role_input in = {
		.board = {.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_LEDS},
		.declared = REMAPPR_PERSONALITY_JOYSTICK_NODE,
	};
	struct remappr_role_output out;

	zassert_equal(remappr_role_resolve(&in, &out), REMAPPR_ROLE_ERR_CAPABILITY);
	zassert_true(out.fallback);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_UNKNOWN);

	in.board.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_ANALOG_AXES | REMAPPR_CAP_LEDS;
	zassert_equal(remappr_role_resolve(&in, &out), REMAPPR_ROLE_OK);
	zassert_false(out.fallback);
	zassert_equal(out.role, REMAPPR_ROLE_NODE);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_JOYSTICK_NODE);
	zassert_equal(out.enabled_modules, (uint32_t)REMAPPR_CAP_LEDS);

	in.board.bits = REMAPPR_CAP_BUTTONS;
	zassert_equal(remappr_role_resolve(&in, &out), REMAPPR_ROLE_OK);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_JOYSTICK_NODE);
}

ZTEST(role_mgr, test_recovery_resolves_node_with_no_modules)
{
	/* RECOVERY (§G) is a deliberate personality, not a degraded fallback: it
	 * resolves OK as a NODE with only always-on core modules. */
	struct remappr_role_input in = {
		.board = {.bits = FULL_CAPS},
		.declared = REMAPPR_PERSONALITY_RECOVERY,
	};
	struct remappr_role_output out;

	int rc = remappr_role_resolve(&in, &out);

	zassert_equal(rc, REMAPPR_ROLE_OK);
	zassert_false(out.fallback); /* honored, NOT a safe-default substitution */
	zassert_equal(out.role, REMAPPR_ROLE_NODE);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_RECOVERY);
	zassert_equal(out.enabled_modules, 0U);
	zassert_equal(out.node_role_mask,
		      (uint32_t)(REMAPPR_ROLE_STANDALONE_MAIN | REMAPPR_ROLE_USB_OUTPUT));
}

ZTEST(role_mgr, test_recovery_ignores_requested_modules)
{
	/* Recovery never brings up optional hardware even if modules are requested. */
	struct remappr_role_input in = {
		.board = {.bits = FULL_CAPS},
		.declared = REMAPPR_PERSONALITY_RECOVERY,
		.requested_modules = REMAPPR_CAP_RGB | REMAPPR_CAP_LEDS,
	};
	struct remappr_role_output out;

	zassert_equal(remappr_role_resolve(&in, &out), REMAPPR_ROLE_OK);
	zassert_equal(out.enabled_modules, 0U);
}

ZTEST(role_mgr, test_recovery_resolves_on_bare_board)
{
	/* Board-agnostic: recovery declares no hard capability, so it resolves even
	 * on a board with nothing. */
	struct remappr_role_input in = {
		.board = {.bits = 0U},
		.declared = REMAPPR_PERSONALITY_RECOVERY,
	};
	struct remappr_role_output out;

	zassert_equal(remappr_role_resolve(&in, &out), REMAPPR_ROLE_OK);
	zassert_false(out.fallback);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_RECOVERY);
	zassert_equal(out.enabled_modules, 0U);
}

ZTEST(role_mgr, test_null_args_rejected)
{
	struct remappr_role_output out = {.personality = REMAPPR_PERSONALITY_MOUSE_NODE,
					 .fallback = false};
	struct remappr_role_input in = {.declared = REMAPPR_PERSONALITY_KEYBOARD_NODE};

	/* NULL input with a valid out: still returns an error, but out must be the
	 * safe default per the contract ("out is ALWAYS fully written"). */
	zassert_equal(remappr_role_resolve(NULL, &out), REMAPPR_ROLE_ERR_PERSONALITY);
	zassert_true(out.fallback);
	zassert_equal(out.personality, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_equal(out.enabled_modules, 0U);

	/* NULL out is the one unavoidable exception (nothing to write into). */
	zassert_equal(remappr_role_resolve(&in, NULL), REMAPPR_ROLE_ERR_PERSONALITY);
}

/* ---- pure bridges to the frozen enums ------------------------------------ */

ZTEST(role_mgr, test_device_type_personality_roundtrip)
{
	zassert_equal(remappr_personality_from_device_type(REMAPPR_RADIO_DEV_KEYBOARD),
		      REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_equal(remappr_personality_from_device_type(REMAPPR_RADIO_DEV_MOUSE),
		      REMAPPR_PERSONALITY_MOUSE_NODE);
	zassert_equal(remappr_personality_from_device_type(REMAPPR_RADIO_DEV_JOYSTICK),
		      REMAPPR_PERSONALITY_JOYSTICK_NODE);
	zassert_equal(remappr_personality_from_device_type(REMAPPR_RADIO_DEV_NONE),
		      REMAPPR_PERSONALITY_UNKNOWN);
	zassert_equal(remappr_personality_from_device_type(REMAPPR_RADIO_DEV_CONFIG_TOOL),
		      REMAPPR_PERSONALITY_UNKNOWN);

	zassert_equal(remappr_personality_to_device_type(REMAPPR_PERSONALITY_KEYBOARD_NODE),
		      REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(remappr_personality_to_device_type(REMAPPR_PERSONALITY_MOUSE_NODE),
		      REMAPPR_RADIO_DEV_MOUSE);
	zassert_equal(remappr_personality_to_device_type(REMAPPR_PERSONALITY_JOYSTICK_NODE),
		      REMAPPR_RADIO_DEV_JOYSTICK);
	zassert_equal(remappr_personality_to_device_type(REMAPPR_PERSONALITY_UNKNOWN),
		      REMAPPR_RADIO_DEV_NONE);
}

ZTEST(role_mgr, test_role_to_node_role_mask)
{
	zassert_equal(remappr_role_to_node_role_mask(REMAPPR_ROLE_NODE),
		      (uint32_t)(REMAPPR_ROLE_STANDALONE_MAIN | REMAPPR_ROLE_USB_OUTPUT));
	zassert_equal(remappr_role_to_node_role_mask(REMAPPR_ROLE_DONGLE),
		      (uint32_t)REMAPPR_ROLE_USB_OUTPUT);
	zassert_equal(remappr_role_to_node_role_mask(REMAPPR_ROLE_RADIO_COPROCESSOR),
		      (uint32_t)REMAPPR_ROLE_RADIO_OUTPUT);
	zassert_equal(remappr_role_to_node_role_mask(REMAPPR_ROLE_DEVKIT),
		      (uint32_t)REMAPPR_ROLE_STANDALONE_MAIN);
}

ZTEST(role_mgr, test_role_for_personality_and_known)
{
	zassert_equal(remappr_role_for_personality(REMAPPR_PERSONALITY_KEYBOARD_NODE),
		      REMAPPR_ROLE_NODE);
	zassert_equal(remappr_role_for_personality(REMAPPR_PERSONALITY_MOUSE_NODE),
		      REMAPPR_ROLE_NODE);

	zassert_true(remappr_personality_is_known(REMAPPR_PERSONALITY_KEYBOARD_NODE));
	zassert_true(remappr_personality_is_known(REMAPPR_PERSONALITY_MOUSE_NODE));
	zassert_true(remappr_personality_is_known(REMAPPR_PERSONALITY_RECOVERY));
	zassert_true(remappr_personality_is_known(REMAPPR_PERSONALITY_JOYSTICK_NODE));
	zassert_false(remappr_personality_is_known(REMAPPR_PERSONALITY_UNKNOWN));
	zassert_false(remappr_personality_is_known(REMAPPR_PERSONALITY_DONGLE));
}

ZTEST_SUITE(role_mgr, NULL, NULL, NULL, NULL, NULL);
