# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_radio_proto_test)

target_sources(app PRIVATE
	src/test_packet.c
	src/test_beacon.c
	src/test_tdma.c
	src/test_kbd_tx.c
	src/test_failsafe.c
	src/test_chanmap.c
	src/test_golden.c
	src/test_fuzz.c
)
