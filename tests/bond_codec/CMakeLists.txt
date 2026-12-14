# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_bond_codec_test)

# bond_codec.h is a board-only subsys header; pull it (and the remappr public
# headers it includes, which live in their modules' include/) in directly so the
# pure codec is testable on native_sim without CONFIG_REMAPPR.
set(FW ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_include_directories(app PRIVATE
	${FW}/subsys/remappr/radio_link
	${FW}/include
	${FW}/lib/radio_link/include
	${FW}/lib/radio_crypto/include
	${FW}/lib/radio_proto/include
)

target_sources(app PRIVATE
	src/test_bond_codec.c
)

# <psa/crypto.h> (pulled in via radio_crypto.h) lives in the mbedTLS interface.
if(CONFIG_MBEDTLS)
  target_link_libraries(app PRIVATE mbedTLS)
endif()
