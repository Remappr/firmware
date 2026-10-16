# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(sensor.c sensor_control.c sensor_store.c)

# The registry: a const (ROM) iterable section gathering every
# REMAPPR_SENSOR_DEFINE() entry, as subsys/remappr/module_mgr does for modules.
zephyr_linker_sources(SECTIONS sensor_sections.ld)
