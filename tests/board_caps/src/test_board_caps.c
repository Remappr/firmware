/*
 * Devicetree-backed board caps test (§4): the native_sim overlay declares a
 * remappr,capabilities node with has-usb-hid / has-matrix / has-rgb, so
 * remappr_board_caps() must report exactly those (plus any inferred), and not
 * the capabilities the node omits.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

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
	zassert_false(remappr_caps_has(caps, REMAPPR_CAP_DISPLAY));
}

ZTEST_SUITE(board_caps, NULL, NULL, NULL, NULL, NULL);
