# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_cluster_mouse_test)

# D5 part 3 (docs/plans/universal-device-model.md §9.2): a mouse member's forwarder and
# uplink sink against the coordinator service and a keyboard's pointer
# accumulator, joined by a stubbed node bus. The cluster, HID and node-bus
# symbols are set for this app only, so neither subsystem (USB stack, bus
# threads) is built.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(KB_DIR ${FW_DIR}/app/remappr/src/node/keyboard)
set(CL_DIR ${FW_DIR}/subsys/remappr/cluster)
target_sources(app PRIVATE src/test_cluster_mouse.c src/log_node.c
	${CL_DIR}/cluster_coord.c ${CL_DIR}/cluster_fwd.c ${CL_DIR}/cluster_uplink.c
	${KB_DIR}/kb_node_bus.c ${KB_DIR}/kb_pointer.c)
target_include_directories(app PRIVATE ${KB_DIR} ${KB_DIR}/..)
target_compile_definitions(app PRIVATE
	CONFIG_REMAPPR_NODE_KEYBOARD=1
	CONFIG_REMAPPR_HID=1 CONFIG_REMAPPR_HID_MOUSE=1 CONFIG_REMAPPR_NODE_BUS=1
	CONFIG_REMAPPR_HOST_LINK=1
	CONFIG_REMAPPR_CLUSTER_FWD=1 CONFIG_REMAPPR_CLUSTER_FWD_MOUSE=1
	CONFIG_REMAPPR_CLUSTER_UPLINK=1 CONFIG_REMAPPR_CLUSTER_FALLBACK_MS=0
	CONFIG_REMAPPR_CLUSTER_MOTION=1 CONFIG_REMAPPR_KB_TICK_MS=5
	CONFIG_REMAPPR_NODE_BUS_ROSTER=1)
# The role observers' link-time list, so the test fires the keyboard's own.
zephyr_linker_sources(SECTIONS ${FW_DIR}/subsys/remappr/node_bus/node_bus_role_sections.ld)
