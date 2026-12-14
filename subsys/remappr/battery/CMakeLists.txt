# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(battery_svc.c)
# Link-time registry of battery listeners (REMAPPR_BATTERY_LISTENER_DEFINE).
zephyr_linker_sources(SECTIONS battery_sections.ld)
