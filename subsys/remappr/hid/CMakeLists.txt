# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(usbd.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID hid.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID_MOUSE mouse.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID_GAMEPAD gamepad.c)
