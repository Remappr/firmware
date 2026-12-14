# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# Pure curve + telemetry codec (native_sim-tested).
zephyr_library_sources(battery.c)
# Devicetree-selected measurement backend (fuel gauge / ADC divider / none).
zephyr_library_sources(battery_read.c)
