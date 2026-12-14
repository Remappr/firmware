# Remappr firmware: one app, every image (docs/universal-device-model.md §3).
# A preset picks the image: `-DFILE_SUFFIX=<preset>` selects prj_<preset>.conf,
# boards/<board>_<preset>.overlay/.conf and sysbuild_<preset>.conf (Zephyr's
# own suffix lookup). The preset's conf sets REMAPPR_IMAGE_*, which picks the
# sources below.
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

# The memory map (REMAPPR_FLASHMAP, see sysbuild.cmake) on a build without
# sysbuild (--no-sysbuild, IDE presets): the app gets the same overlay. Under
# sysbuild, sysbuild.cmake hands it to this image instead.
if(REMAPPR_FLASHMAP AND NOT SYSBUILD)
  foreach(_m ${REMAPPR_FLASHMAP})
    cmake_path(ABSOLUTE_PATH _m BASE_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} NORMALIZE)
    if(NOT EXISTS ${_m})
      message(FATAL_ERROR "REMAPPR_FLASHMAP: ${_m} not found")
    endif()
    list(APPEND EXTRA_DTC_OVERLAY_FILE ${_m})
  endforeach()
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr)

add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_COPROC src/coproc)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_DONGLE src/dongle)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_NODE src/node)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_SIM src/sim)
