# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_part_off_wake_test)

target_sources(app PRIVATE src/test_part_off_wake.c)
if(DEFINED OFF_WAKE_DEAD)
  target_compile_definitions(app PRIVATE OFF_WAKE_DEAD=1)
endif()
