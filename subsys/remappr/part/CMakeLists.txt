# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(part.c)
# Procedure results kept per unit: only where a part has one and there is a
# settings store to keep it in.
if(CONFIG_REMAPPR_PART_RESULTS AND CONFIG_SETTINGS)
  zephyr_library_sources(part_store.c)
endif()
# The shared adapter of dimmable outputs (LED strips, displays): with power levels.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_POWER_LEVELS part_output.c)
# The SENSOR namespace: only where there is a control plane.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONTROL part_control.c)

# The registry: a const (ROM) iterable section gathering every
# REMAPPR_PART_DEFINE() entry, as subsys/remappr/module_mgr does for modules.
zephyr_linker_sources(SECTIONS part_sections.ld)
