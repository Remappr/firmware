# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

target_sources(app PRIVATE main.c)

# Receiver glue — board-gated (native_sim smoke builds stay boot-log only).
# dongle.c = bring-up + main loop; dongle_relay.c = RUCP §6 host<->node control
# relay (cross-TU helpers in dongle_internal.h, active under CONTROL_USB);
# dongle_config.c = settings from a pushed config (TBL_DONGLE).
target_sources_ifdef(CONFIG_REMAPPR_DONGLE_HUB app PRIVATE dongle.c dongle_relay.c bonds.c
		     dongle_config.c channels.c)
target_sources_ifdef(CONFIG_REMAPPR_USBD app PRIVATE usb.c)
# PHY-HAL hub backend (radio_phy.h) builds in the wireless family library
# (subsys/remappr/wireless/nordic/phy_esb_hub.c), linked via
# CONFIG_REMAPPR_WIRELESS — no per-app source line.

# dongle_hub.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds.
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
