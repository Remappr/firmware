# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(cluster.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_FWD cluster_fwd.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_UPLINK cluster_uplink.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_RELAY cluster_relay.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_ESB_PEER peer_esb/peer_esb.c peer_esb/peer_hub.c
	peer_esb/peer_input.c)
