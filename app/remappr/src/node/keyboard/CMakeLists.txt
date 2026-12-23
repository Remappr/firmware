# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

# keyboard.c is the composition root; the kb_*.c units own one responsibility each
# and share cross-TU declarations through kb_internal.h (each guards its body
# with CONFIG_REMAPPR_HID, so a headless/native_sim build compiles them empty).
target_sources(app PRIVATE keyboard.c kb_layout.c kb_config.c
		       kb_sinks.c kb_control.c kb_engine.c
		       kb_node_bus.c
		       kb_pointer.c kb_screen.c)

# node_counts.h, for the engine.
target_include_directories(app PRIVATE .)

# Under CONFIG_REMAPPR_CONTROL_AUTH, keyboard.c includes control_auth.h which pulls
# in <psa/crypto.h> — take the include paths from the mbedTLS interface lib on
# PSA-via-mbedTLS builds (no-op otherwise, so legacy builds are unaffected).
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
