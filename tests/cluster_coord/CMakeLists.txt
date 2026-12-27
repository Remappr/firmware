# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_cluster_coord_test)

# The coordinator service alone, against a stubbed node bus and host link: no
# keyboard, no engine. The node-bus symbols are set for this app only, so the bus
# threads are not built.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_sources(app PRIVATE src/test_cluster_coord.c src/log_cluster.c
	${FW_DIR}/subsys/remappr/cluster/cluster_coord.c)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_NODE_BUS=1
	CONFIG_REMAPPR_NODE_BUS_ROSTER=1)
# The role observers' link-time list, so the test fires the service's own.
zephyr_linker_sources(SECTIONS ${FW_DIR}/subsys/remappr/node_bus/node_bus_role_sections.ld)
