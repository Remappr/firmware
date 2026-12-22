# Wireless MCU-family library (subsys/remappr/wireless/include/remappr/wireless.h).
#
# One family's radio backends are linked per image; the family switch
# (wireless.c) + the per-family descriptors live here. Built whenever
# CONFIG_REMAPPR_WIRELESS is set (subsys/remappr/wireless/Kconfig) — on the node,
# the coprocessor AND the dongle. Role gating keeps the device PHY out of the
# dongle and the hub PHY out of nodes, so one role TU compiles per image; an
# ESB-peer image (REMAPPR_RADIO_PHY_DUAL_ROLE) has both, owned one at a time.
#
# Adding a family = a new source line here gated on its CONFIG_REMAPPR_WIRELESS_
# FAMILY_<X> / CONFIG_REMAPPR_RADIO_PHY_<X>. See docs/dev/adding-a-wireless-
# family.md.
#
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()

# The family switch + bring-up log — always present when the lib builds.
zephyr_library_sources(wireless.c)

# --- Nordic (nRF / ESB) family -----------------------------------------------
zephyr_library_sources_ifdef(CONFIG_REMAPPR_WIRELESS_FAMILY_NORDIC nordic/wireless_nordic.c)
if(CONFIG_REMAPPR_RADIO_PHY_ESB)
  # Both ESB roles share nordic/ (esb_phy_caps.h, phy_esb_common.h — resolved as
  # co-located quoted includes). The role symbols keep the device backend off
  # the dongle and the hub backend off the nodes.
  zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_LINK_SVC nordic/phy_esb_dev.c)
  zephyr_library_sources_ifdef(CONFIG_REMAPPR_DONGLE_HUB     nordic/phy_esb_hub.c)
endif()
# The nRF flash driver's radio sync backend: its interface header is private.
if(CONFIG_SOC_FLASH_NRF_RADIO_SYNC_ESB)
  zephyr_library_sources(nordic/flash_sync_esb.c)
  zephyr_library_include_directories(${ZEPHYR_BASE}/drivers/flash)
endif()

# The one owner of the radio when both roles are built (ESB peer, §8.4).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE phy_role.c)

# --- Mock (native_sim loopback template) -------------------------------------
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_MOCK mock/phy_mock.c)

# radio_phy.h -> radio_crypto.h -> <psa/crypto.h>: take the include paths from
# the mbedTLS interface lib on PSA-via-mbedTLS builds (mirrors radio_link).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
