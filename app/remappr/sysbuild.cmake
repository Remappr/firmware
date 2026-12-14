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

# The image's class and hardware identity as protected TLVs (firmware update
# plan, phase 2; boards-and-config plan, step 11): FW_APPLY refuses an image
# built for another class or hw_id (subsys/remappr/bootloader/fw_slot.c,
# REMAPPR_FW_TLV_*). Class numbers are REMAPPR_FW_CLASS_* in
# remappr/bootloader.h. hw_id defaults to the board target; the app gets the
# same string as CONFIG_REMAPPR_HW_ID, so the two cannot disagree. The optional
# 0xa2 hardware hash is only read by the host.
if(SB_CONFIG_REMAPPR_MCUBOOT AND NOT SB_CONFIG_REMAPPR_IMAGE_CLASS STREQUAL "")
  set(_remappr_classes keyboard mouse joystick dongle coproc)
  list(FIND _remappr_classes "${SB_CONFIG_REMAPPR_IMAGE_CLASS}" _remappr_class)
  math(EXPR _remappr_class "${_remappr_class} + 1")
  set(_remappr_hw_id "${SB_CONFIG_REMAPPR_HW_ID}")
  if(_remappr_hw_id STREQUAL "")
    set(_remappr_hw_id "${BOARD}${BOARD_QUALIFIERS}")
  endif()
  # 63: fw_slot.c's buffer (REMAPPR_FW_HW_ID_MAX).
  string(LENGTH "${_remappr_hw_id}" _remappr_len)
  if(NOT _remappr_hw_id MATCHES "^[a-z0-9/_:@-]+$" OR _remappr_len GREATER 63)
    message(FATAL_ERROR "SB_CONFIG_REMAPPR_HW_ID '${_remappr_hw_id}': "
                        "1 to 63 characters of [a-z0-9/_:@-]")
  endif()
  set(_remappr_tlvs "--custom-tlv 0xa0 0x0${_remappr_class} --custom-tlv 0xa1 ${_remappr_hw_id}")
  if(NOT SB_CONFIG_REMAPPR_HW_HASH STREQUAL "")
    string(LENGTH "${SB_CONFIG_REMAPPR_HW_HASH}" _remappr_len)
    if(NOT SB_CONFIG_REMAPPR_HW_HASH MATCHES "^[0-9a-f]+$" OR NOT _remappr_len EQUAL 16)
      message(FATAL_ERROR "SB_CONFIG_REMAPPR_HW_HASH '${SB_CONFIG_REMAPPR_HW_HASH}': "
                          "16 lowercase hex digits")
    endif()
    string(APPEND _remappr_tlvs " --custom-tlv 0xa2 0x${SB_CONFIG_REMAPPR_HW_HASH}")
  endif()
  set_config_string(${DEFAULT_IMAGE} CONFIG_REMAPPR_HW_ID "${_remappr_hw_id}")
  set_config_string(${DEFAULT_IMAGE} CONFIG_MCUBOOT_EXTRA_IMGTOOL_ARGS "${_remappr_tlvs}")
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
