# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_radio_phy_test)

# Compile the mock PHY directly (it is not pulled in via Kconfig here — no
# family/role is set, so the wireless library and any ESB backend stay out and
# cannot collide with the mock's exported remappr_phy_dev / remappr_phy_hub
# symbols). The mock lives in the wireless vendor-family partition's mock slot.
set(WL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/wireless)
if(DUAL_ROLE)
  # One radio, both roles (ESB peer, §8.4): the owner and its guards, and the
  # peer link's ACK-payload modes (D6 part 8a).
  target_sources(app PRIVATE src/test_role.c src/test_ack.c ${WL_DIR}/mock/phy_mock.c
    ${WL_DIR}/phy_role.c)
  target_compile_definitions(app PRIVATE CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE=1
    CONFIG_REMAPPR_RADIO_PHY_ACK_LINK=1)
else()
  target_sources(app PRIVATE src/test_conformance.c ${WL_DIR}/mock/phy_mock.c)
endif()
