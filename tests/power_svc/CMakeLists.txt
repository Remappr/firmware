# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_power_svc_test)

target_sources(app PRIVATE src/test_power_svc.c)
# The blob builder of the config_blob suite (TBL_POWER blobs).
target_include_directories(app PRIVATE ../config_blob/src)
