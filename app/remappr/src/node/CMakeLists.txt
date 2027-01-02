# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

if(NOT CONFIG_REMAPPR_NODE_KEYBOARD AND NOT CONFIG_REMAPPR_NODE_MOUSE AND
   NOT CONFIG_REMAPPR_NODE_JOYSTICK)
	message(FATAL_ERROR "This node has no function: set CONFIG_REMAPPR_NODE_KEYBOARD, "
		"CONFIG_REMAPPR_NODE_MOUSE or CONFIG_REMAPPR_NODE_JOYSTICK (a preset does: "
		"-DFILE_SUFFIX=keyboard, mouse or joystick).")
endif()
if(CONFIG_REMAPPR_NODE_JOYSTICK AND CONFIG_REMAPPR_NODE_MOUSE AND NOT CONFIG_REMAPPR_NODE_KEYBOARD)
	message(FATAL_ERROR "A pointer and a gamepad share a node only with a keyboard, which "
		"owns the config: set CONFIG_REMAPPR_NODE_KEYBOARD too.")
endif()
if(CONFIG_REMAPPR_NODE_KEYBOARD AND CONFIG_REMAPPR_NODE_JOYSTICK AND
   ((CONFIG_REMAPPR_HID AND NOT CONFIG_REMAPPR_HID_GAMEPAD) OR
    (CONFIG_REMAPPR_HID_GAMEPAD AND NOT CONFIG_REMAPPR_HID)))
	message(FATAL_ERROR "A keyboard with a gamepad needs both USB interfaces, hid_kbd and "
		"hid_gamepad, in the devicetree (remappr/keyboard-hid.dtsi, remappr/gamepad-hid.dtsi).")
endif()
if(CONFIG_REMAPPR_NODE_KEYBOARD AND CONFIG_REMAPPR_NODE_MOUSE AND
   ((CONFIG_REMAPPR_HID AND NOT CONFIG_REMAPPR_HID_MOUSE) OR
    (CONFIG_REMAPPR_HID_MOUSE AND NOT CONFIG_REMAPPR_HID)))
	message(FATAL_ERROR "A keyboard with a pointer needs both USB interfaces, hid_kbd and "
		"hid_mouse, in the devicetree (remappr/keyboard-hid.dtsi has them).")
endif()
if(CONFIG_REMAPPR_NODE_BUS_MAIN AND NOT CONFIG_REMAPPR_NODE_KEYBOARD AND
   NOT CONFIG_REMAPPR_CLUSTER_COORD)
	message(FATAL_ERROR "This node is the main of its node bus (CONFIG_REMAPPR_NODE_BUS_MAIN) "
		"but cannot pass on what its members type: their keys would be lost. Only a "
		"keyboard, or a mouse with the USB keyboard interface (hid_kbd) and the behavior "
		"engine, can be a cluster's coordinator.")
endif()

# USB does not start with an interface enabled that nothing registers. hid_consumer
# and hid_sysctrl work without hid_kbd on a mouse or joystick (REMAPPR_HID_AUX).
dt_nodelabel(udc NODELABEL "zephyr_udc0")
if(udc AND NOT CONFIG_REMAPPR_HID)
	dt_node_has_status(udc_on PATH "${udc}" STATUS okay)
	dt_nodelabel(kbd NODELABEL "hid_kbd")
	if(udc_on AND kbd AND CONFIG_REMAPPR_NODE_KEYBOARD)
		message(FATAL_ERROR "A keyboard needs its USB interface: enable hid_kbd in the "
			"devicetree.")
	endif()
	dt_nodelabel(nkro NODELABEL "hid_nkro")
	if(udc_on AND nkro)
		dt_node_has_status(nkro_on PATH "${nkro}" STATUS okay)
		if(nkro_on)
			message(FATAL_ERROR "hid_nkro is enabled without hid_kbd, which it falls "
				"back to: enable hid_kbd in the devicetree, or turn hid_nkro off.")
		endif()
	endif()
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
