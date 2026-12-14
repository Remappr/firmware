# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(usbd.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID hid.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID_MOUSE mouse.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID_GAMEPAD gamepad.c)
