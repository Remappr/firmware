# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_peer_link_test)

# The mock PHY's ESB model plays the air (as tests/radio_phy compiles it): one
# role per image, so both ends own the mock radio at once.
set(WL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/wireless)
target_sources(app PRIVATE src/test_peer_link.c ${WL_DIR}/mock/phy_mock.c)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_RADIO_PHY_ACK_LINK=1)
