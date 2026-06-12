# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_radio_crypto_test)

target_sources(app PRIVATE
	src/test_pairing.c
	src/test_session.c
)
