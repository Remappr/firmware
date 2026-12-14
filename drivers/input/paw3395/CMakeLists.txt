# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_include_directories(include)
zephyr_library_sources(remappr_paw3395.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_PAW3395_SHELL remappr_paw3395_shell.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_PAW3395_ADAPTER remappr_paw3395_adapter.c)
