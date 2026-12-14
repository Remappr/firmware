# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_control_auth_dispatch_test)

target_sources(app PRIVATE src/test_control_auth_dispatch.c)
# Reuse the blob encoder from the config_blob test suite (sealed push pipeline).
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
