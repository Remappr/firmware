# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(config_consumer.c)
zephyr_linker_sources(SECTIONS config_consumer_sections.ld)
