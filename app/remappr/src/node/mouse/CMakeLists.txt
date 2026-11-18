# SPDX-License-Identifier: Apache-2.0

target_sources(app PRIVATE mouse.c)
# Settings from a pushed config + the control plane; only with the HID path
# (native_sim builds the boot log alone).
target_sources_ifdef(CONFIG_REMAPPR_HID_MOUSE app PRIVATE
	mouse_config.c mouse_sensor.c)
if(CONFIG_REMAPPR_HID_MOUSE AND CONFIG_REMAPPR_DEVICE_CONFIG AND CONFIG_REMAPPR_REPORT_RATE)
	target_sources(app PRIVATE mouse_rate.c)
endif()
