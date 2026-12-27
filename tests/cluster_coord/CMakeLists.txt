# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_kb_coordinator_test)

# The real coordinator merge from the keyboard app, against stubbed transports.
# The HID and node-bus symbols are set for this app only, so neither subsystem
# (USB stack, bus threads) is built.
set(KB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../app/remappr/src/node/keyboard)
target_sources(app PRIVATE src/test_kb_coordinator.c ${KB_DIR}/kb_sinks.c)
target_include_directories(app PRIVATE ${KB_DIR} ${KB_DIR}/..)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID=1 CONFIG_REMAPPR_NODE_BUS=1)
