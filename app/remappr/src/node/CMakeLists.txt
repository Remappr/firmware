# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

if(NOT CONFIG_REMAPPR_NODE_KEYBOARD AND NOT CONFIG_REMAPPR_NODE_MOUSE AND
   NOT CONFIG_REMAPPR_NODE_JOYSTICK)
	message(FATAL_ERROR "This node has no function: set CONFIG_REMAPPR_NODE_KEYBOARD, "
		"CONFIG_REMAPPR_NODE_MOUSE or CONFIG_REMAPPR_NODE_JOYSTICK (a preset does: "
		"-DFILE_SUFFIX=keyboard, mouse or joystick).")
endif()
if((CONFIG_REMAPPR_NODE_JOYSTICK AND (CONFIG_REMAPPR_NODE_KEYBOARD OR CONFIG_REMAPPR_NODE_MOUSE)) OR
   (CONFIG_REMAPPR_NODE_KEYBOARD AND CONFIG_REMAPPR_NODE_MOUSE))
	message(FATAL_ERROR "This node has several functions, which do not work together yet: set "
		"one of CONFIG_REMAPPR_NODE_KEYBOARD, CONFIG_REMAPPR_NODE_MOUSE and "
		"CONFIG_REMAPPR_NODE_JOYSTICK.")
endif()

# The node runtime's one main(), then the functions of this node.
target_sources(app PRIVATE main.c)
zephyr_linker_sources(SECTIONS node_sections.ld)
target_include_directories(app PRIVATE .)
# Only with a HID path (the native_sim boot-log build has nothing to bring up).
if(CONFIG_REMAPPR_BOOT_SEQUENCE)
	target_sources(app PRIVATE node_bringup.c node_input.c node_sinks.c)
	target_sources_ifdef(CONFIG_REMAPPR_RGB_LED app PRIVATE node_lighting.c)
endif()
target_sources_ifdef(CONFIG_REMAPPR_SAFE_MODE_SVC app PRIVATE node_safe_mode.c)

add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_KEYBOARD keyboard)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_ENGINE engine)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_MOUSE mouse)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_JOYSTICK joystick)
