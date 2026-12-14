# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_rgb_led_test)

target_sources(app PRIVATE src/test_rgb_led.c src/test_rgb_led_part.c src/test_rgb_render.c)
