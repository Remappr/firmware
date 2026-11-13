# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_part_store_test)

target_sources(app PRIVATE src/test_part_store.c)
# The store's entry points are private to the subsystem.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/part)
