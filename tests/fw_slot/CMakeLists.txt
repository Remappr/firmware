# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_fw_slot_test)

target_sources(app PRIVATE src/test_fw_slot.c)
# FW_APPLY reboots; the test sees the call instead (src/test_fw_slot.c).
zephyr_ld_options(-Wl,--wrap=sys_reboot)
# TBL_UPDATE blobs, built as the config_blob tests build theirs.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
