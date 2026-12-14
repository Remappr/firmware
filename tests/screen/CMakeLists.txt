# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_screen_test)

target_sources(app PRIVATE src/test_screen.c src/test_host.c)
# The blob + TBL_DISPLAY builders of the config_blob suite.
target_include_directories(app PRIVATE ../config_blob/src)
