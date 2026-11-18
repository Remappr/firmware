# Remappr firmware: one app, every image (docs/universal-device-model.md §3).
# A preset picks the image: `-DFILE_SUFFIX=<preset>` selects prj_<preset>.conf,
# boards/<board>_<preset>.overlay/.conf and sysbuild_<preset>.conf (Zephyr's
# own suffix lookup). The preset's conf sets REMAPPR_IMAGE_*, which picks the
# sources below.
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

# The keyboard's radio_local_keyboard.conf config slots, on a board that carves
# them only with it (a sysbuild build gets them from sysbuild.cmake instead).
include(${CMAKE_CURRENT_LIST_DIR}/radio_local.cmake)
remappr_radio_local_overlay("${EXTRA_CONF_FILE}" "${BOARD}" _remappr_slots_overlay)
if(_remappr_slots_overlay)
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${_remappr_slots_overlay})
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr)

add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_COPROC src/coproc)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_DONGLE src/dongle)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_MOUSE src/mouse)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_JOYSTICK src/joystick)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_KEYBOARD src/keyboard)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_SIM src/sim)
