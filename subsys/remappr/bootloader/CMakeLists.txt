# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(bootloader.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_FW_SLOT fw_slot.c)
