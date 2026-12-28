# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# Split across TUs for navigability; cross-TU helpers are the nb_* declarations
# in node_bus_internal.h. The §6 election and §19 config-sync planes are each
# gated to their Kconfig.
zephyr_library_sources(node_bus.c node_bus_rx.c node_bus_uart.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ELECTION node_bus_election.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC node_bus_elect_mac.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_ROSTER node_bus_roster.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_KEY_XFER node_bus_cluster_key.c)
if(CONFIG_REMAPPR_NODE_BUS_ROSTER)
  zephyr_linker_sources(SECTIONS node_bus_role_sections.ld)
endif()
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC node_bus_config_sync.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_POWER node_bus_power.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_FN_REPORT node_bus_fn_report.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_ESB_PEER node_bus_esb.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CLUSTER_BLE_PEER node_bus_ble.c)

# The §6 (N5b) election MAC includes <remappr/crypto_core.h>, which pulls in
# <psa/crypto.h>. On a PSA-via-mbedTLS target (STM32 and native_sim; Nordic parts
# get it from nrf_security) the header only resolves through the mbedTLS
# interface library — the same link lib/crypto_core itself takes. Without this an
# ELECT_MAC build fails at the include, not at a symbol.
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
