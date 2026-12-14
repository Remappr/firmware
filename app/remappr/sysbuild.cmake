# Sysbuild image hook (included after images are added, before each is
# configured) — see sysbuild_add_subdirectory() in sysbuild_extensions.cmake.
#
# The memory map (firmware update plan, phase 4): one devicetree overlay, a
# config input given as -DREMAPPR_FLASHMAP=<file>[;<file>] (a product JSON, a
# test scenario, board-gen). It holds the partitions (MCUboot, the two image
# slots, config, storage) and any RAM carve both images must agree on. sysbuild
# applies the same file to the app and to MCUboot, so the two cannot disagree.
# Without it a build uses the board's own devicetree map. A relative path is
# taken from this app directory.
#
# NOTE: kept in this sysbuild.cmake rather than a sysbuild/CMakeLists.txt — the
# latter REPLACES the sysbuild template entirely (share/sysbuild/CMakeLists.txt),
# dropping find_package(Sysbuild) and the whole image pipeline.
if(REMAPPR_FLASHMAP)
  set(_remappr_maps)
  foreach(_m ${REMAPPR_FLASHMAP})
    cmake_path(ABSOLUTE_PATH _m BASE_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} NORMALIZE)
    if(NOT EXISTS ${_m})
      message(FATAL_ERROR "REMAPPR_FLASHMAP: ${_m} not found")
    endif()
    list(APPEND _remappr_maps ${_m})
  endforeach()
  sysbuild_cache_set(VAR ${DEFAULT_IMAGE}_EXTRA_DTC_OVERLAY_FILE APPEND REMOVE_DUPLICATES
                     ${_remappr_maps})
  if(SB_CONFIG_BOOTLOADER_MCUBOOT)
    sysbuild_cache_set(VAR mcuboot_EXTRA_DTC_OVERLAY_FILE APPEND REMOVE_DUPLICATES
                       ${_remappr_maps})
  endif()
endif()

# The image's class and board as protected TLVs (firmware update plan, phase 2):
# FW_APPLY refuses an image built for another class or board
# (subsys/remappr/bootloader/fw_slot.c, REMAPPR_FW_TLV_*). Class numbers are
# REMAPPR_FW_CLASS_* in remappr/bootloader.h.
if(SB_CONFIG_REMAPPR_MCUBOOT AND NOT SB_CONFIG_REMAPPR_IMAGE_CLASS STREQUAL "")
  set(_remappr_classes keyboard mouse joystick dongle coproc)
  list(FIND _remappr_classes "${SB_CONFIG_REMAPPR_IMAGE_CLASS}" _remappr_class)
  math(EXPR _remappr_class "${_remappr_class} + 1")
  set_config_string(${DEFAULT_IMAGE} CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS
    "--custom-tlv 0xa0 0x0${_remappr_class} --custom-tlv 0xa1 ${BOARD}${BOARD_QUALIFIERS}")
endif()

# MCUboot's own update mode (Kconfig.sysbuild, REMAPPR_MCUBOOT_DFU): its config
# for MCUboot, and the route it adds for the app to report (FW_GET_INFO).
if(SB_CONFIG_REMAPPR_MCUBOOT_DFU_USB)
  sysbuild_cache_set(VAR mcuboot_EXTRA_CONF_FILE APPEND REMOVE_DUPLICATES
                     ${CMAKE_CURRENT_LIST_DIR}/sysbuild/usb-dfu-mcuboot.conf)
  sysbuild_cache_set(VAR ${DEFAULT_IMAGE}_EXTRA_DTC_OVERLAY_FILE APPEND REMOVE_DUPLICATES
                     ${CMAKE_CURRENT_LIST_DIR}/sysbuild/usb-dfu-app.overlay)
elseif(SB_CONFIG_REMAPPR_MCUBOOT_DFU_NONE)
  sysbuild_cache_set(VAR mcuboot_EXTRA_CONF_FILE APPEND REMOVE_DUPLICATES
                     ${CMAKE_CURRENT_LIST_DIR}/sysbuild/no-dfu-mcuboot.conf)
endif()
