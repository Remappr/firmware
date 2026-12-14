# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(ble.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BLE_CONTROL ble_control.c)
