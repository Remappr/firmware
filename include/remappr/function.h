/*
 * Remappr functions (docs/plans/universal-device-model.md §2.3): the host interfaces
 * an image exposes, as a build-time bitmask. GET_PERSONALITY_MAP reports it in
 * the u32 tail after hw_caps (§3.4). The bit values are a wire ABI, mirrored in
 * tools/control_cli/remappr_proto.py (FUNCTION_NAMES) and the app's
 * protocol.ts (Fn): append only, never renumber.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_FUNCTION_H_
#define REMAPPR_FUNCTION_H_

#include <zephyr/sys/util.h>

#define REMAPPR_FN_KBD      BIT(0) /* boot + NKRO keyboard, usages 0..0xA7 */
#define REMAPPR_FN_CONSUMER BIT(1) /* consumer control (media keys)        */
#define REMAPPR_FN_SYSCTRL  BIT(2) /* system control (power, sleep)        */
#define REMAPPR_FN_POINTER  BIT(3) /* mouse: buttons, motion, wheel        */
#define REMAPPR_FN_GAMEPAD  BIT(4) /* gamepad / joystick                   */

/* The keyboard interface (CONFIG_REMAPPR_HID) carries the keyboard, consumer
 * and system-control reports; so does the dongle's composite device, which
 * replays them for its nodes, with its mouse interface. */
#define REMAPPR_FN_KEYS_ (REMAPPR_FN_KBD | REMAPPR_FN_CONSUMER | REMAPPR_FN_SYSCTRL)

/** The functions this image built. */
#define REMAPPR_FUNCTION_BITS                                                                      \
	((IS_ENABLED(CONFIG_REMAPPR_HID) || IS_ENABLED(CONFIG_REMAPPR_DONGLE_HUB)                  \
		  ? REMAPPR_FN_KEYS_                                                               \
		  : 0U) |                                                                          \
	 (IS_ENABLED(CONFIG_REMAPPR_HID_MOUSE) || IS_ENABLED(CONFIG_REMAPPR_BLE_MOUSE) ||          \
			  IS_ENABLED(CONFIG_REMAPPR_DONGLE_HUB)                                    \
		  ? REMAPPR_FN_POINTER                                                             \
		  : 0U) |                                                                          \
	 (IS_ENABLED(CONFIG_REMAPPR_HID_GAMEPAD) || IS_ENABLED(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)  \
		  ? REMAPPR_FN_GAMEPAD                                                             \
		  : 0U))

#endif /* REMAPPR_FUNCTION_H_ */
