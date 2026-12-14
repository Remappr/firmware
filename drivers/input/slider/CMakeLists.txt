# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_include_directories(include)
zephyr_library_sources(remappr_slider.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_SLIDER_ADAPTER remappr_slider_adapter.c)
