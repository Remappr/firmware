# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_fn_report_test)

target_sources(app PRIVATE src/wire.c)
if(CONFIG_REMAPPR_NODE_BUS_MAIN)
  target_sources(app PRIVATE src/test_coordinator.c)
elseif(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
  target_sources(app PRIVATE src/test_member.c src/test_relay.c)
else()
  target_sources(app PRIVATE src/test_old_relay.c)
endif()
# The blob encoder of the config_blob suite (a config pulled during a stream), and
# the port's link operations, which the modelled wire replaces.
target_include_directories(app PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src
  ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/node_bus)
