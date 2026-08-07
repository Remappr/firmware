cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_keyboard_node)

# main.c is the composition root; the kb_*.c units own one responsibility each
# and share cross-TU declarations through src/kb_internal.h (each guards its body
# with CONFIG_REMAPPR_HID, so a headless/native_sim build compiles them empty).
target_sources(app PRIVATE src/main.c src/kb_layout.c src/kb_input.c src/kb_config.c
		       src/kb_rgb.c src/kb_sinks.c src/kb_control.c src/kb_engine.c
		       src/kb_bench.c src/kb_status_led.c src/kb_node_bus.c
		       src/kb_pointer.c)

# Under CONFIG_REMAPPR_CONTROL_AUTH, main.c includes control_auth.h which pulls
# in <psa/crypto.h> — take the include paths from the mbedTLS interface lib on
# PSA-via-mbedTLS builds (no-op otherwise, so legacy builds are unaffected).
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
