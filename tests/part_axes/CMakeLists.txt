# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_part_axes_test)

target_sources(app PRIVATE src/test_part_axes.c)
target_sources_ifdef(CONFIG_REMAPPR_POWER app PRIVATE src/test_axes_power.c)

# Reuse the blob encoder from the config_blob test suite.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
