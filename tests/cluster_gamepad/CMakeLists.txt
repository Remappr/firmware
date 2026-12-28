# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_cluster_gamepad_test)

# The coordinator's gamepad alone, against a stubbed node bus and host link. The
# node-bus symbols are set for this app only, so the bus is not built.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_sources(app PRIVATE src/test_cluster_gamepad.c
	${CMAKE_CURRENT_SOURCE_DIR}/../cluster_coord/src/log_cluster.c
	${FW_DIR}/subsys/remappr/cluster/cluster_gamepad.c)
target_include_directories(app PRIVATE ${FW_DIR}/subsys/remappr/cluster)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_NODE_BUS=1
	CONFIG_REMAPPR_NODE_BUS_FN_REPORT=1 CONFIG_REMAPPR_CLUSTER_GAMEPAD=1
	CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS=1000 CONFIG_REMAPPR_APP_LOOP=1)
if(BUSY_GRACE)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_NODE_BUS_FAILOVER=1
		CONFIG_REMAPPR_NODE_BUS_BUSY_TIMEOUT_MS=2500)
endif()
