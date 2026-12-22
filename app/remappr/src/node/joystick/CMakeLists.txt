# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

target_sources(app PRIVATE joystick.c)
# node_counts.h, for the engine.
target_include_directories(app PRIVATE .)

if(NOT CONFIG_REMAPPR_HID_GAMEPAD AND NOT CONFIG_REMAPPR_BOOT_LOG_STUB)
	message(FATAL_ERROR "Joystick image has no gamepad HID interface "
		"(CONFIG_REMAPPR_HID_GAMEPAD=n): it would build a boot-log stub that does "
		"nothing. Declare the USB gamepad interface in the board's devicetree, or "
		"set CONFIG_REMAPPR_BOOT_LOG_STUB=y for a smoke build.")
endif()
# Settings from a pushed config, calibration and the control plane; only with
# the HID path (native_sim builds the boot log alone).
target_sources_ifdef(CONFIG_REMAPPR_HID_GAMEPAD app PRIVATE
	joystick_inputs.c joystick_config.c joystick_cal.c)
