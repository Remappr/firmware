# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

target_sources(app PRIVATE mouse.c)
# node_counts.h, for the engine.
target_include_directories(app PRIVATE .)

if(NOT CONFIG_REMAPPR_HID_MOUSE AND NOT CONFIG_REMAPPR_BOOT_LOG_STUB)
	message(FATAL_ERROR "Mouse image has no pointer HID interface "
		"(CONFIG_REMAPPR_HID_MOUSE=n): it would build a boot-log stub that does "
		"nothing. Declare the USB pointer interface in the board's devicetree, or "
		"set CONFIG_REMAPPR_BOOT_LOG_STUB=y for a smoke build.")
endif()
# Settings from a pushed config + the control plane; only with the HID path
# (native_sim builds the boot log alone).
target_sources_ifdef(CONFIG_REMAPPR_HID_MOUSE app PRIVATE
	mouse_config.c mouse_sensor.c)
if(CONFIG_REMAPPR_HID_MOUSE AND CONFIG_REMAPPR_DEVICE_CONFIG AND CONFIG_REMAPPR_REPORT_RATE)
	target_sources(app PRIVATE mouse_rate.c)
endif()
