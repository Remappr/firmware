# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_cluster_uplink_test)

# The member side alone (docs/plans/universal-device-model.md §5.4, §9.2): the real
# host-link arbiter, uplink sink and forwarder, over a stubbed node bus and a stubbed
# USB cable. The cluster, HID and node-bus symbols are set for this app only, so
# neither subsystem (USB stack, bus threads) is built.
set(CL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/cluster)
target_sources(app PRIVATE src/test_cluster_uplink.c
	${CL_DIR}/cluster_fwd.c ${CL_DIR}/cluster_uplink.c)
target_compile_definitions(app PRIVATE
	CONFIG_REMAPPR_HID=1 CONFIG_REMAPPR_NODE_BUS=1
	CONFIG_REMAPPR_CLUSTER_FWD=1 CONFIG_REMAPPR_CLUSTER_FWD_KBD=1
	CONFIG_REMAPPR_CLUSTER_UPLINK=1 CONFIG_REMAPPR_CLUSTER_FALLBACK_MS=0)
if(NOT JOYSTICK)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_MOUSE=1
		CONFIG_REMAPPR_CLUSTER_FWD_MOUSE=1)
endif()
if(JOYSTICK OR GAMEPAD)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_GAMEPAD=1
		CONFIG_REMAPPR_NODE_BUS_FN_REPORT=1 CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD=1)
endif()
if(COMPOSITE)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE=1)
endif()
