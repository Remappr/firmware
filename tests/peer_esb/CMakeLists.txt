# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_peer_esb_test)

set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_sources(app PRIVATE src/test_peer_esb.c
	${FW_DIR}/subsys/remappr/cluster/peer_esb/peer_esb.c
	${FW_DIR}/subsys/remappr/cluster/peer_esb/peer_hub.c
	${FW_DIR}/subsys/remappr/cluster/peer_esb/peer_input.c
	${FW_DIR}/lib/node_proto/input_motion.c
	${FW_DIR}/subsys/remappr/wireless/mock/phy_mock.c
	${FW_DIR}/subsys/remappr/wireless/phy_role.c)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE=1
	CONFIG_REMAPPR_RADIO_PHY_ACK_LINK=1
	CONFIG_REMAPPR_CLUSTER_ESB_PEER=1
	CONFIG_REMAPPR_CLUSTER_ESB_PEER_HUB_STACK=4096)
