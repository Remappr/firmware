# SPDX-License-Identifier: Apache-2.0

# keyboard.c is the composition root; the kb_*.c units own one responsibility each
# and share cross-TU declarations through kb_internal.h (each guards its body
# with CONFIG_REMAPPR_HID, so a headless/native_sim build compiles them empty).
target_sources(app PRIVATE keyboard.c kb_layout.c kb_input.c kb_config.c
		       kb_rgb.c kb_sinks.c kb_control.c kb_engine.c
		       kb_node_bus.c
		       kb_pointer.c kb_screen.c)
target_sources_ifdef(CONFIG_REMAPPR_CLUSTER_UPLINK app PRIVATE kb_uplink.c)

# Under CONFIG_REMAPPR_CONTROL_AUTH, keyboard.c includes control_auth.h which pulls
# in <psa/crypto.h> — take the include paths from the mbedTLS interface lib on
# PSA-via-mbedTLS builds (no-op otherwise, so legacy builds are unaffected).
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
