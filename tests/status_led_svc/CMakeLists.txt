# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_status_led_svc_test)

target_sources(app PRIVATE src/test_status_led_svc.c src/test_status_led_part.c)
