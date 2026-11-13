# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(screen.c)
# The value sources (REMAPPR_SCREEN_SOURCE_DEFINE), a const iterable section.
zephyr_linker_sources(SECTIONS screen_sections.ld)
