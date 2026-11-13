# SPDX-License-Identifier: Apache-2.0

zephyr_library()
# Pure power-level clock (native_sim-tested); subsys/remappr/power drives it.
zephyr_library_sources(power.c off_wake_plan.c)
