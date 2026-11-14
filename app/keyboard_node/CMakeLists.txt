cmake_minimum_required(VERSION 3.20.0)

# radio_local.conf's config slots, on a board that carves them only with it
# (a sysbuild build gets them from sysbuild.cmake instead).
include(${CMAKE_CURRENT_LIST_DIR}/radio_local.cmake)
remappr_radio_local_overlay("${EXTRA_CONF_FILE}" "${BOARD}" _remappr_slots_overlay)
if(_remappr_slots_overlay)
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${_remappr_slots_overlay})
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_keyboard_node)

# main.c is the composition root; the kb_*.c units own one responsibility each
# and share cross-TU declarations through src/kb_internal.h (each guards its body
# with CONFIG_REMAPPR_HID, so a headless/native_sim build compiles them empty).
target_sources(app PRIVATE src/main.c src/kb_layout.c src/kb_input.c src/kb_config.c
		       src/kb_rgb.c src/kb_sinks.c src/kb_control.c src/kb_engine.c
		       src/kb_node_bus.c
		       src/kb_pointer.c src/kb_screen.c)

# Under CONFIG_REMAPPR_CONTROL_AUTH, main.c includes control_auth.h which pulls
# in <psa/crypto.h> — take the include paths from the mbedTLS interface lib on
# PSA-via-mbedTLS builds (no-op otherwise, so legacy builds are unaffected).
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
