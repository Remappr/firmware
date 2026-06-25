# SPDX-License-Identifier: Apache-2.0

zephyr_library()
# Split across TUs for navigability; cross-TU helpers are the nb_* declarations
# in node_bus_internal.h. The §6 election plane is gated to its Kconfig.
zephyr_library_sources(node_bus.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ELECTION node_bus_election.c)
