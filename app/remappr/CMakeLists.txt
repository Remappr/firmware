# Remappr firmware: one app, every image (docs/plans/universal-device-model.md §3).
# A preset picks the image: `-DFILE_SUFFIX=<preset>` selects prj_<preset>.conf,
# boards/<board>_<preset>.overlay/.conf and sysbuild_<preset>.conf (Zephyr's
# own suffix lookup). The preset's conf sets REMAPPR_IMAGE_*, which picks the
# sources below.
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)

# The memory map (REMAPPR_FLASHMAP, see sysbuild.cmake) on a build without
# sysbuild (--no-sysbuild, IDE presets): the app gets the same overlay. Under
# sysbuild, sysbuild.cmake hands it to this image instead.
if(REMAPPR_FLASHMAP AND NOT SYSBUILD)
  include(${CMAKE_CURRENT_LIST_DIR}/flashmap.cmake)
  remappr_flashmap_files(_remappr_maps ${REMAPPR_FLASHMAP})
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${_remappr_maps})
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr)

# Kconfig.hw REMAPPR_NO_CONFIG_STORE: a node or dongle needs its config slots.
if((CONFIG_REMAPPR_IMAGE_NODE OR CONFIG_REMAPPR_IMAGE_DONGLE) AND NOT CONFIG_REMAPPR_NO_CONFIG_STORE)
  dt_nodelabel(_remappr_cfg NODELABEL config_a_partition)
  if(NOT _remappr_cfg)
    message(FATAL_ERROR "No config_a_partition in the devicetree: pass the board's memory "
                        "map (-DREMAPPR_FLASHMAP=<controller>[:<map>] or a file), or build "
                        "without a config store on purpose (CONFIG_REMAPPR_NO_CONFIG_STORE=y).")
  endif()
endif()

add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_COPROC src/coproc)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_DONGLE src/dongle)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_NODE src/node)
add_subdirectory_ifdef(CONFIG_REMAPPR_IMAGE_SIM src/sim)
