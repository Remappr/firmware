# SPDX-License-Identifier: Apache-2.0

target_sources(app PRIVATE main.c)
target_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC app PRIVATE seed_config.c)
