# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(power_svc.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_POWER_OFF power_off.c)
zephyr_linker_sources(SECTIONS power_sections.ld)
