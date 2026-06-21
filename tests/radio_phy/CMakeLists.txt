# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_radio_phy_test)

# Compile the mock PHY directly (it is not pulled in via the Kconfig choice,
# which is gated on REMAPPR_RADIO_LOCAL || REMAPPR_DONGLE_HUB — neither set
# here, so the subsys library and any ESB backend stay out and cannot collide
# with the mock's exported remappr_phy_dev / remappr_phy_hub symbols).
target_sources(app PRIVATE
	src/test_conformance.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/radio_link/phy_mock.c)
