# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_include_directories(include)
zephyr_library_sources(remappr_slider.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_SLIDER_ADAPTER remappr_slider_adapter.c)
