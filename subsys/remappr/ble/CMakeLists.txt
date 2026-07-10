# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(ble.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BLE_CONTROL ble_control.c)
