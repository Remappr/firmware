# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(module_mgr.c)

# Link-time module registry: a const (ROM) iterable section gathering every
# REMAPPR_MODULE_DEFINE() entry. Uses the portable .ld-snippet mechanism so it
# works out-of-tree on every linker (native_sim + ARM), unlike a bare
# zephyr_iterable_section() call which only feeds in-tree linker generation.
zephyr_linker_sources(SECTIONS module_mgr_sections.ld)
