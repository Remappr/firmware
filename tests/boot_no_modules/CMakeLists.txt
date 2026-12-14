# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_boot_no_modules_test)

# Reuse the config_blob test's header-only blob builder.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../config_blob/src)

target_sources(app PRIVATE src/test_boot_no_modules.c)
