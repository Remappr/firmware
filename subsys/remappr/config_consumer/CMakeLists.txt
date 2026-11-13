# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(config_consumer.c)
zephyr_linker_sources(SECTIONS config_consumer_sections.ld)
