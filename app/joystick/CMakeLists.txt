cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_joystick)

target_sources(app PRIVATE src/main.c)
# Settings from a pushed config, calibration and the control plane; only with
# the HID path (native_sim builds the boot log alone).
target_sources_ifdef(CONFIG_REMAPPR_HID_GAMEPAD app PRIVATE
	src/joystick_inputs.c src/joystick_config.c src/joystick_cal.c
	src/joystick_control.c)
