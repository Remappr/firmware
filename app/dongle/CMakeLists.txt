cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_dongle)

target_sources(app PRIVATE src/main.c)

# Receiver glue — board-gated (native_sim smoke builds stay boot-log only).
# dongle.c = bring-up + main loop; dongle_relay.c = RUCP §6 host<->node control
# relay (cross-TU helpers in dongle_internal.h, active under CONTROL_USB).
target_sources_ifdef(CONFIG_REMAPPR_DONGLE_HUB app PRIVATE src/dongle.c src/dongle_relay.c src/bonds.c src/led.c)
target_sources_ifdef(CONFIG_REMAPPR_USBD app PRIVATE src/usb.c)
# PHY-HAL hub backend (radio_phy.h). ESB is the reference; the shared ESB caps
# header lives in the subsys, so add it to the include path.
target_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_ESB app PRIVATE src/phy_esb_hub.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/radio_link)

# dongle_hub.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds.
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
