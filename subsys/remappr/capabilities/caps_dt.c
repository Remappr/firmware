/*
 * Devicetree-backed board capabilities (§4). Resolves a board's
 * `remappr,capabilities` node into a pure struct remappr_capabilities at link
 * time, OR'd with a few capabilities reliably inferred from the rest of the
 * devicetree (so boards need only declare what cannot be inferred). The result
 * is consumed by config validation, the role manager and the module manager.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/devicetree.h>

#include <remappr/board_caps.h>

/* ---- explicit remappr,capabilities node --------------------------------- */

#if DT_HAS_COMPAT_STATUS_OKAY(remappr_capabilities)

#define CAPS_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_capabilities)
#define CAP_DT(prop, bit) (DT_PROP(CAPS_NODE, prop) ? (uint32_t)(bit) : 0u)

#define CAPS_FROM_NODE                                                                              \
	(CAP_DT(has_usb, REMAPPR_CAP_USB) | CAP_DT(has_usb_hid, REMAPPR_CAP_USB_HID) |              \
	 CAP_DT(has_radio_2g4, REMAPPR_CAP_RADIO_2G4) | CAP_DT(has_ble, REMAPPR_CAP_BLE) |          \
	 CAP_DT(has_buttons, REMAPPR_CAP_BUTTONS) | CAP_DT(has_matrix, REMAPPR_CAP_MATRIX) |        \
	 CAP_DT(has_encoders, REMAPPR_CAP_ENCODERS) | CAP_DT(has_sliders, REMAPPR_CAP_SLIDERS) |    \
	 CAP_DT(has_touch, REMAPPR_CAP_TOUCH) | CAP_DT(has_pointer, REMAPPR_CAP_POINTER) |          \
	 CAP_DT(has_imu, REMAPPR_CAP_IMU) | CAP_DT(has_rgb, REMAPPR_CAP_RGB) |                      \
	 CAP_DT(has_leds, REMAPPR_CAP_LEDS) | CAP_DT(has_display, REMAPPR_CAP_DISPLAY) |            \
	 CAP_DT(has_haptic, REMAPPR_CAP_HAPTIC) | CAP_DT(has_battery, REMAPPR_CAP_BATTERY) |        \
	 CAP_DT(has_flash_storage, REMAPPR_CAP_FLASH_STORAGE) |                                     \
	 CAP_DT(has_analog_axes, REMAPPR_CAP_ANALOG_AXES) |                                         \
	 CAP_DT(has_hid_gamepad, REMAPPR_CAP_HID_GAMEPAD))

#else
#define CAPS_FROM_NODE 0u
#endif

/* ---- inferred from the rest of the devicetree --------------------------- */

/* zephyr_udc0 is the conventional NODE LABEL of the USB device controller (the
 * one remappr_usbd binds to), not a /chosen property — DT_HAS_CHOSEN never
 * matched it. */
#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(zephyr_udc0))
#define CAPS_INFER_USB ((uint32_t)REMAPPR_CAP_USB)
#else
#define CAPS_INFER_USB 0u
#endif

/* Either matrix scanner: Zephyr's gpio-kbd-matrix or Remappr's own driver
 * (runtime diode direction, drivers/input). */
#if DT_HAS_COMPAT_STATUS_OKAY(gpio_kbd_matrix) || DT_HAS_COMPAT_STATUS_OKAY(remappr_kbd_matrix)
#define CAPS_INFER_MATRIX ((uint32_t)REMAPPR_CAP_MATRIX)
#else
#define CAPS_INFER_MATRIX 0u
#endif

/* Hardware that has its own devicetree node: the node being enabled is the
 * fact (docs/plans/input-layout-joystick-plan.md §1). A stock gpio-qdec is not
 * listed: it is always an ENCODER part (drivers/input/qdec/remappr_qdec_adapter.c),
 * and remappr_caps_runtime(), which every consumer reads, takes
 * CAP_ENCODERS from the registered parts. Status LEDs and displays are parts
 * of classes that map to no capability there, so their nodes are the fact. */
#define CAP_IF_COMPAT(compat, bit) (DT_HAS_COMPAT_STATUS_OKAY(compat) ? (uint32_t)(bit) : 0u)

#define CAPS_INFER_NODES                                                                            \
	(CAP_IF_COMPAT(zephyr_hid_device, REMAPPR_CAP_USB_HID) |                                    \
	 CAP_IF_COMPAT(gpio_keys, REMAPPR_CAP_BUTTONS) |                                            \
	 CAP_IF_COMPAT(nordic_nrf_qdec, REMAPPR_CAP_ENCODERS) |                                     \
	 CAP_IF_COMPAT(remappr_status_led, REMAPPR_CAP_LEDS) |                                      \
	 CAP_IF_COMPAT(remappr_display, REMAPPR_CAP_DISPLAY) |                                      \
	 CAP_IF_COMPAT(remappr_mouse, REMAPPR_CAP_POINTER) |                                        \
	 CAP_IF_COMPAT(remappr_slider, REMAPPR_CAP_SLIDERS) |                                       \
	 CAP_IF_COMPAT(remappr_battery, REMAPPR_CAP_BATTERY) |                                      \
	 CAP_IF_COMPAT(remappr_haptic, REMAPPR_CAP_HAPTIC) |                                        \
	 CAP_IF_COMPAT(analog_axis, REMAPPR_CAP_ANALOG_AXES))

static const struct remappr_capabilities board_caps = {
	.bits = CAPS_FROM_NODE | CAPS_INFER_USB | CAPS_INFER_MATRIX | CAPS_INFER_NODES,
};

const struct remappr_capabilities *remappr_board_caps(void)
{
	return &board_caps;
}
