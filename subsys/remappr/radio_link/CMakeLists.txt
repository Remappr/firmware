# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# §13 backends. LOCAL (single-chip tier): the link core runs on this SoC over
# in-process ESB. SPI (split tier): a thin shim drives the radio coprocessor —
# the core, crypto and bonds live there (§14), so neither builds here.
# An ESB peer image's radio is the peer link only (§8.4): its own glue over
# lib/peer_link, and no lib/radio_link.
if(CONFIG_REMAPPR_RADIO_LOCAL AND CONFIG_REMAPPR_CLUSTER_ESB_PEER)
  zephyr_library_sources(radio_link_peer.c)
elseif(CONFIG_REMAPPR_RADIO_LOCAL)
  zephyr_library_sources(radio_link.c)
endif()
# PHY-HAL backends (radio_phy.h) moved to the vendor-family partition
# subsys/remappr/wireless/ (nordic/phy_esb_dev.c, mock/phy_mock.c). This library
# keeps only the device link SERVICE glue.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_SPI radio_link_spi.c)
# A cluster member reports its live role to the dongle (radio_link_role.c).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ROSTER radio_link_role.c)
# A radio node serves GET_ERROR_COUNTERS and UNPAIR_RADIO (radio_link_control.c).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONTROL radio_link_control.c)
# radio_crypto.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds (LOCAL tier only).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
