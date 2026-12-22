# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_haptic_svc_test)

if(CONFIG_REMAPPR_NODE_BUS)
  target_sources(app PRIVATE src/test_haptic_svc.c)
else()
  target_sources(app PRIVATE src/test_haptic_local.c)
endif()
