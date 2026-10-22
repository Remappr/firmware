# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(part.c part_control.c part_store.c)

# The registry: a const (ROM) iterable section gathering every
# REMAPPR_PART_DEFINE() entry, as subsys/remappr/module_mgr does for modules.
zephyr_linker_sources(SECTIONS part_sections.ld)
