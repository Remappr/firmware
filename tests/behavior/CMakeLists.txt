# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_behavior_test)

target_sources(app PRIVATE
	src/test_mod_morph.c
	src/test_sticky_key.c
	src/test_toggle.c
	src/test_key_repeat.c
	src/test_chord.c
	src/test_layer_verbs.c
	src/test_system_verbs.c
	src/test_text_verbs.c
	src/test_consumer.c
	src/test_autocorrect_engine.c
	src/test_sysctrl.c
	src/test_pointer_macro.c
	src/test_peripheral.c
	src/test_caps_word.c
	src/test_encoder.c
	src/test_engine_positions.c
	src/test_slider.c
	src/test_system.c
	src/test_mouse.c
	src/test_output_lighting.c
	src/test_layers.c
	src/test_debounce.c
	src/test_queue.c
	src/test_trace_replay.c
	src/test_activation.c
	src/test_engine_regressions.c
	src/test_behavior_list.c
)

# The required test in each behavior package the image builds, and the suite
# generated for them.
file(GLOB package_tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../../behaviors/*/test.c)
foreach(test ${package_tests})
  get_filename_component(package ${test} DIRECTORY)
  get_filename_component(package ${package} NAME)
  string(TOUPPER ${package} package)
  if(CONFIG_REMAPPR_BH_${package})
    target_sources(app PRIVATE ${test})
  endif()
endforeach()
target_sources(app PRIVATE src/test_nothing_stuck.c)
target_include_directories(app PRIVATE src)

# Each family's own suites, built only with the family (lib/behavior/Kconfig).
if(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)
  target_sources(app PRIVATE src/test_tap_hold.c src/test_auto_shift.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_COMBOS)
  target_sources(app PRIVATE src/test_combos.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_MACROS)
  target_sources(app PRIVATE src/test_macro.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)
  target_sources(app PRIVATE src/test_tap_dance.c src/test_leader.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_UNICODE)
  target_sources(app PRIVATE src/test_unicode.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)
  target_sources(app PRIVATE src/test_conditional_layers.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK)
  target_sources(app PRIVATE src/test_native_fallback.c)
endif()
if(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)
  target_sources(app PRIVATE src/test_key_overrides.c)
endif()
