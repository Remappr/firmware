/*
 * The capabilities an image reports to the host (GET_PERSONALITY_MAP hw_caps):
 * the board's devicetree caps, the hardware the image's build turns on and
 * the parts it registered.
 * One source for every image — keyboard, mouse, joystick, dongle — so a host can tell a
 * pointer, encoders or a radio from the bits alone
 * (docs/plans/input-layout-joystick-plan.md §1).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — one function OR-ing a flat table of build-feature bits onto the devicetree caps; no abstraction family.

#include <zephyr/sys/util.h>

#include <remappr/board_caps.h>
#include <remappr/power_svc.h>

#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif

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

#if defined(CONFIG_REMAPPR_PART)
/* What a part of each class is to a host: a part being registered is the fact,
 * so a new part needs its adapter, not a line in caps_dt.c. */
static const uint32_t class_caps[] = {
	[REMAPPR_SENSOR_CLASS_POINTER] = REMAPPR_CAP_POINTER,
	[REMAPPR_SENSOR_CLASS_TOUCH] = REMAPPR_CAP_TOUCH,
	[REMAPPR_SENSOR_CLASS_IMU] = REMAPPR_CAP_IMU,
	[REMAPPR_SENSOR_CLASS_ANALOG] = REMAPPR_CAP_ANALOG_AXES,
	[REMAPPR_SENSOR_CLASS_MATRIX] = REMAPPR_CAP_MATRIX,
	[REMAPPR_SENSOR_CLASS_ENCODER] = REMAPPR_CAP_ENCODERS,
};

static uint32_t caps_from_parts(void)
{
	uint32_t bits = 0U;

	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const uint8_t cls = remappr_part_at(i)->desc->cls;

		if (cls < ARRAY_SIZE(class_caps)) {
			bits |= class_caps[cls];
		}
	}
	return bits;
}
#else
static uint32_t caps_from_parts(void)
{
	return 0U;
}
#endif

/* The device powers off and an input wakes it (power_off.c decides). */
static uint32_t caps_from_power(void)
{
	return remappr_power_off_capable() ? REMAPPR_CAP_POWER_OFF : 0U;
}

uint32_t remappr_caps_runtime(void)
{
	return remappr_board_caps()->bits | CAPS_FROM_BUILD | caps_from_parts() |
	       caps_from_power();
}
