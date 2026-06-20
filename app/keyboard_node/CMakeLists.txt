cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_keyboard_node)

target_sources(app PRIVATE src/main.c)

# Under CONFIG_REMAPPR_CONTROL_AUTH, main.c includes control_auth.h which pulls
# in <psa/crypto.h> — take the include paths from the mbedTLS interface lib on
# PSA-via-mbedTLS builds (no-op otherwise, so legacy builds are unaffected).
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
