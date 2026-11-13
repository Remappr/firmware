cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_mouse)

target_sources(app PRIVATE src/main.c)
# Settings from a pushed config + the control plane; only with the HID path
# (native_sim builds the boot log alone).
target_sources_ifdef(CONFIG_REMAPPR_HID_MOUSE app PRIVATE
	src/mouse_config.c src/mouse_control.c src/mouse_sensor.c)
if(CONFIG_REMAPPR_HID_MOUSE AND CONFIG_REMAPPR_DEVICE_CONFIG AND CONFIG_REMAPPR_REPORT_RATE)
	target_sources(app PRIVATE src/mouse_rate.c)
endif()
