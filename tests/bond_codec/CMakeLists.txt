# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_bond_codec_test)

# bond_codec.h is a board-only subsys header; pull it (and the remappr public
# headers it includes) in directly so the pure codec is testable on native_sim.
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/radio_link
	${CMAKE_CURRENT_SOURCE_DIR}/../../include
)

target_sources(app PRIVATE
	src/test_bond_codec.c
)

# <psa/crypto.h> (pulled in via radio_crypto.h) lives in the mbedTLS interface.
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
