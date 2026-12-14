# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

target_sources(app PRIVATE main.c)
target_sources_ifdef(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC app PRIVATE seed_config.c)
