# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_node_engine_test)

# The mouse/joystick shared input runtime, built as the mouse image builds it.
set(NODE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../app/remappr/src/node)
target_sources(app PRIVATE src/test_node_engine.c src/test_node_inputs.c
	${NODE_DIR}/engine/node_engine.c
	${NODE_DIR}/node_sinks.c)
target_include_directories(app PRIVATE ${NODE_DIR} src
	${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
