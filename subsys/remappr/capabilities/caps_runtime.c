/*
 * The capabilities an image reports to the host (GET_PERSONALITY_MAP hw_caps):
 * the board's devicetree caps plus the hardware the image's build turns on.
 * One source for every image — keyboard, mouse, joystick, dongle — so a host can tell a
 * pointer, encoders or a radio from the bits alone
 * (docs/input-layout-joystick-plan.md §1).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — one function OR-ing a flat table of build-feature bits onto the devicetree caps; no abstraction family.

#include <zephyr/sys/util.h>

#include <remappr/board_caps.h>

#define CAP_IF(cfg, bit) (IS_ENABLED(cfg) ? (uint32_t)(bit) : 0u)

/* Hardware a build only turns on when it is there. */
#define CAPS_FROM_BUILD                                                                             \
	(CAP_IF(CONFIG_REMAPPR_USBD, REMAPPR_CAP_USB) |                                             \
	 CAP_IF(CONFIG_REMAPPR_HID, REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID) |                        \
	 CAP_IF(CONFIG_REMAPPR_HID_MOUSE, REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID) |                  \
	 CAP_IF(CONFIG_REMAPPR_HID_GAMEPAD,                                                         \
		REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID | REMAPPR_CAP_HID_GAMEPAD) |                  \
	 CAP_IF(CONFIG_REMAPPR_BLE, REMAPPR_CAP_BLE) |                                              \
	 CAP_IF(CONFIG_REMAPPR_RADIO_LINK_SVC, REMAPPR_CAP_RADIO_2G4) |                             \
	 CAP_IF(CONFIG_REMAPPR_RADIO_LOCAL, REMAPPR_CAP_RADIO_2G4) |                                \
	 CAP_IF(CONFIG_REMAPPR_RADIO_SPI, REMAPPR_CAP_RADIO_2G4) |                                  \
	 CAP_IF(CONFIG_REMAPPR_DONGLE_HUB, REMAPPR_CAP_RADIO_2G4) |                                 \
	 CAP_IF(CONFIG_REMAPPR_RGB_LED, REMAPPR_CAP_RGB) |                                          \
	 CAP_IF(CONFIG_REMAPPR_HAPTIC_SVC, REMAPPR_CAP_HAPTIC) |                                    \
	 CAP_IF(CONFIG_REMAPPR_OLED, REMAPPR_CAP_DISPLAY) |                                         \
	 CAP_IF(CONFIG_REMAPPR_CONFIG_STORE_FLASH, REMAPPR_CAP_FLASH_STORAGE))

uint32_t remappr_caps_runtime(void)
{
	return remappr_board_caps()->bits | CAPS_FROM_BUILD;
}
