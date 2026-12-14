# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# Pure power-level clock (native_sim-tested); subsys/remappr/power drives it.
zephyr_library_sources(power.c off_wake_plan.c)
