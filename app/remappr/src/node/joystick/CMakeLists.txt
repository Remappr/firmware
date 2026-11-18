# SPDX-License-Identifier: Apache-2.0

target_sources(app PRIVATE joystick.c)
# Settings from a pushed config, calibration and the control plane; only with
# the HID path (native_sim builds the boot log alone).
target_sources_ifdef(CONFIG_REMAPPR_HID_GAMEPAD app PRIVATE
	joystick_inputs.c joystick_config.c joystick_cal.c)
