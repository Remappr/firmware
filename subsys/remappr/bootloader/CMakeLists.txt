# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(bootloader.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_FW_SLOT fw_slot.c)
