# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_sensor_settings_test)

target_sources(app PRIVATE src/test_values.c src/test_wire.c)
