# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(screen.c)
# The value sources (REMAPPR_SCREEN_SOURCE_DEFINE), a const iterable section.
zephyr_linker_sources(SECTIONS screen_sections.ld)
