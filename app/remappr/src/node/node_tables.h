/*
 * Which config tables a node image applies: a host's new config that declares
 * another node personality may hold only these (remappr/device_config.h). A new
 * table's reader adds it here, under the option that builds the reader.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_TABLES_H_
#define REMAPPR_NODE_TABLES_H_

#include <zephyr/sys/util.h>

#include <remappr/config_blob.h>

#define NODE_TBL(id)         BIT64(REMAPPR_TBL_##id)
#define NODE_TBL_IF(opt, id) (IS_ENABLED(opt) ? NODE_TBL(id) : 0U)

/* The keymap's tables. The engine's own checks refuse an entry in one whose
 * behavior family, encoder or slider the image lacks. */
#define NODE_TABLES_KEYMAP                                                                         \
	(NODE_TBL(LAYER) | NODE_TBL(BINDING) | NODE_TBL(BEHAVIOR) | NODE_TBL(SUBS) |               \
	 NODE_TBL(COMBO) | NODE_TBL(MACRO) | NODE_TBL(CONDITIONAL) | NODE_TBL(KEY_OVERRIDE) |      \
	 NODE_TBL(LEADER) | NODE_TBL(POSHOLD) | NODE_TBL(ALT_REPEAT) | NODE_TBL(ENCODER) |         \
	 NODE_TBL(SLIDER))

/* The cluster tables: only the keyboard reads them (kb_config.c). */
#define NODE_TABLES_CLUSTER                                                                        \
	(NODE_TBL_IF(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD, CLUSTER) |                              \
	 NODE_TBL_IF(CONFIG_REMAPPR_NODE_BUS_ELECTION, CLUSTER_SEC) |                              \
	 NODE_TBL_IF(CONFIG_REMAPPR_NODE_BUS, LINK_PROFILE))

/* NAMES is for the app to read back: no image applies it, none has to. */
#define NODE_TABLES                                                                                \
	(NODE_TBL(PERSONALITY) | NODE_TBL(NAMES) |                                                 \
	 (IS_ENABLED(CONFIG_REMAPPR_NODE_ENGINE) ? NODE_TABLES_KEYMAP : 0U) |                      \
	 (IS_ENABLED(CONFIG_REMAPPR_NODE_KEYBOARD) ? NODE_TABLES_CLUSTER : 0U) |                   \
	 ((IS_ENABLED(CONFIG_REMAPPR_NODE_MOUSE) || IS_ENABLED(CONFIG_REMAPPR_HID_MOUSE))          \
		  ? NODE_TBL(MOUSE)                                                                \
		  : 0U) |                                                                          \
	 ((!IS_ENABLED(CONFIG_REMAPPR_NODE_KEYBOARD) ||                                            \
	   IS_ENABLED(CONFIG_REMAPPR_PERSONALITY_ADAPTER))                                         \
		  ? NODE_TBL(ACTION_BINDING)                                                       \
		  : 0U) |                                                                          \
	 NODE_TBL_IF(CONFIG_REMAPPR_NODE_JOYSTICK, JOYSTICK) |                                     \
	 NODE_TBL_IF(CONFIG_REMAPPR_AUTOCORRECT, AUTOCORRECT) |                                    \
	 NODE_TBL_IF(CONFIG_REMAPPR_RADIO_LINK_SVC, RADIO) |                                       \
	 NODE_TBL_IF(CONFIG_REMAPPR_BLE, LINK_PROFILE) |                                           \
	 NODE_TBL_IF(CONFIG_REMAPPR_BOOTLOADER, UPDATE) |                                          \
	 NODE_TBL_IF(CONFIG_REMAPPR_PART, SENSOR) | NODE_TBL_IF(CONFIG_REMAPPR_POWER, POWER) |     \
	 NODE_TBL_IF(CONFIG_REMAPPR_SCREEN, DISPLAY) |                                             \
	 NODE_TBL_IF(CONFIG_REMAPPR_RGB_LED, RGB) | NODE_TBL_IF(CONFIG_REMAPPR_RGB_LED, LIGHTING))

#endif /* REMAPPR_NODE_TABLES_H_ */
