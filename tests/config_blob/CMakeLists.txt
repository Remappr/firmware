# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_config_blob_test)

target_sources(app PRIVATE
	src/test_container.c
	src/test_cluster_sides.c
	src/test_composite.c
	src/test_conditional_decode.c
	src/test_key_override_decode.c
	src/test_leader_decode.c
	src/test_encoder_decode.c
	src/test_slider_decode.c
	src/test_input_refusal.c
	src/test_family_check.c
	src/test_macro_call_check.c
	src/test_decode.c
	src/test_e2e.c
	src/test_fuzz.c
	src/test_fuzz_wire.c
	src/test_golden.c
	src/test_golden_canonical.c
	src/test_golden_encode.c
	src/test_macro_decode.c
	src/test_rgb_decode.c
	src/test_mouse_decode.c
	src/test_cluster_decode.c
	src/test_personality_decode.c
	src/test_action_decode.c
	src/test_encode.c
	src/test_link_profile_decode.c
	src/test_dongle_decode.c
	src/test_radio_decode.c
	src/test_power_decode.c
	src/test_update_decode.c
	src/test_display_decode.c
	src/test_joystick_decode.c
	src/test_sensor_decode.c
	src/test_config_check.c
	src/test_table_limits.c
)

# Golden blobs, embedded as byte arrays: the firmware-produced ones
# (test_golden_encode.c) and the client-compiled one (test_golden.c). The TS
# client keeps copies of the same files.
set(golden_gen_dir ${ZEPHYR_BINARY_DIR}/include/generated)
foreach(golden fw_keymap_rich fw_keymap_plain client_basic)
	generate_inc_file_for_target(app
		${CMAKE_CURRENT_SOURCE_DIR}/golden/${golden}.bin
		${golden_gen_dir}/${golden}.bin.inc)
endforeach()
