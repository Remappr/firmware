# SPDX-License-Identifier: Apache-2.0

zephyr_library()
# Split across TUs for navigability; cross-TU helpers are the nb_* declarations
# in node_bus_internal.h. The §6 election and §19 config-sync planes are each
# gated to their Kconfig.
zephyr_library_sources(node_bus.c node_bus_rx.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ELECTION node_bus_election.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC node_bus_elect_mac.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ROSTER node_bus_roster.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC node_bus_config_sync.c)
