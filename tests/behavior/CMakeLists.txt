# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_behavior_test)

target_sources(app PRIVATE
	src/test_tap_hold.c
	src/test_mod_morph.c
	src/test_tap_dance.c
	src/test_macro.c
	src/test_sticky_key.c
	src/test_toggle.c
	src/test_key_repeat.c
	src/test_chord.c
	src/test_layer_verbs.c
	src/test_system_verbs.c
	src/test_text_verbs.c
	src/test_consumer.c
	src/test_unicode.c
	src/test_autocorrect_engine.c
	src/test_sysctrl.c
	src/test_pointer_macro.c
	src/test_peripheral.c
	src/test_caps_word.c
	src/test_auto_shift.c
	src/test_key_overrides.c
	src/test_leader.c
	src/test_encoder.c
	src/test_engine_positions.c
	src/test_slider.c
	src/test_conditional_layers.c
	src/test_system.c
	src/test_mouse.c
	src/test_output_lighting.c
	src/test_layers.c
	src/test_combos.c
	src/test_debounce.c
	src/test_queue.c
	src/test_trace_replay.c
	src/test_activation.c
	src/test_engine_regressions.c
)
