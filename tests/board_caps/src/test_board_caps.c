/*
 * Devicetree-backed board caps test (§4): the native_sim overlay declares a
 * remappr,capabilities node with has-usb-hid / has-matrix / has-rgb, so
 * remappr_board_caps() must report exactly those (plus any inferred), and not
 * the capabilities the node omits.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/devicetree.h>
#include <remappr/board_caps.h>
#include <zephyr/ztest.h>

ZTEST(board_caps, test_declared_caps_present)
{
	const struct remappr_capabilities *caps = remappr_board_caps();

	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_USB_HID));
	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_MATRIX));
	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_RGB));
}

ZTEST(board_caps, test_undeclared_caps_absent)
{
	const struct remappr_capabilities *caps = remappr_board_caps();

	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_BLE));
	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_HAPTIC));
#if !DT_HAS_COMPAT_STATUS_OKAY(remappr_display)
	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_DISPLAY));
#endif
}

ZTEST(board_caps, test_new_declared_bits)
{
	const struct remappr_capabilities *caps = remappr_board_caps();

	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_HID_GAMEPAD));
	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_ANALOG_AXES),
		      "no analog-axis node and not declared");
}

/* A node of its own is the fact: a pointer sensor and gpio-keys buttons need
 * no declaration (input-layout plan §1). */
ZTEST(board_caps, test_caps_inferred_from_nodes)
{
	const struct remappr_capabilities *caps = remappr_board_caps();

	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_POINTER));
	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_BUTTONS));
	/* Even with a gpio-qdec (inferred.overlay): an encoder's cap comes from
	 * its registered part (tests/part_encoder), not from devicetree. */
	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_ENCODERS),
		      "encoders are part-derived");
#if !DT_HAS_COMPAT_STATUS_OKAY(remappr_status_led)
	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_LEDS), "no status LED node");
#endif
}

#if DT_HAS_COMPAT_STATUS_OKAY(remappr_status_led)
/* inferred.overlay: the nodes a generated shield carries. A status LED is an
 * LED and a display part is a display; their part classes map to no
 * capability, so the nodes are the fact. */
ZTEST(board_caps, test_shield_nodes_inferred)
{
	const struct remappr_capabilities *caps = remappr_board_caps();

	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_LEDS));
	zassert_true(remappr_caps_has(caps, REMAPPR_CAP_DISPLAY));
}
#endif

/* This test image turns on no hardware feature, so what it reports is exactly
 * the board's caps. */
ZTEST(board_caps, test_runtime_is_board_plus_build)
{
	zassert_equal(remappr_caps_runtime(), remappr_board_caps()->bits);
}

ZTEST_SUITE(board_caps, NULL, NULL, NULL, NULL, NULL);
