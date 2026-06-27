# SPDX-License-Identifier: Apache-2.0

zephyr_library()
# Pure curve + telemetry codec (native_sim-tested).
zephyr_library_sources(battery.c)
# Devicetree-selected measurement backend (fuel gauge / ADC divider / none).
zephyr_library_sources(battery_read.c)
