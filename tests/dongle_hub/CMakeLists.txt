# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_dongle_hub_test)

target_sources(app PRIVATE
	src/test_hub.c
	src/test_report_fifo.c
)
