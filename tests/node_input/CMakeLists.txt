# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_node_input_test)

# The node's real input router (app/remappr/src/node/node_input.c) over a fake
# function. The device runtime needs a USB control interface, so only its input
# queue helper is built here.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(NODE_DIR ${FW_DIR}/app/remappr/src/node)
target_sources(app PRIVATE src/test_node_input.c ${NODE_DIR}/node_input.c
	${FW_DIR}/subsys/remappr/device_runtime/device_runtime_input.c)
target_include_directories(app PRIVATE ${NODE_DIR} src
	${FW_DIR}/subsys/remappr/device_runtime/include)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL=2)
# The node's link-time list of functions.
zephyr_linker_sources(SECTIONS ${NODE_DIR}/node_sections.ld)
