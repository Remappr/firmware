# Sysbuild image hook (included after images are added, before each is
# configured) — see sysbuild_add_subdirectory() in sysbuild_extensions.cmake.
#
# Board-scoped MCUboot flash map: MCUboot computes its slot addresses from its
# own devicetree, so it needs a copy of the frozen Remappr flash map (plan §22).
# That map cannot live in one board-agnostic sysbuild/mcuboot.overlay because the
# partition parent node differs per SoC (&cpuapp_rram on nRF54, &flash0 on
# STM32U5A5). Pick the matching overlay by board name and hand it to the mcuboot
# image. Boards with no map file here (native_sim, nrf52840dk) build without
# MCUboot and ignore this.
#
# NOTE: kept in this sysbuild.cmake rather than a sysbuild/CMakeLists.txt — the
# latter REPLACES the sysbuild template entirely (share/sysbuild/CMakeLists.txt),
# dropping find_package(Sysbuild) and the whole image pipeline.

set(_remappr_mcuboot_map
    ${CMAKE_CURRENT_LIST_DIR}/sysbuild/mcuboot_flashmap/${BOARD}.overlay)
if(EXISTS ${_remappr_mcuboot_map})
  set(mcuboot_DTC_OVERLAY_FILE ${_remappr_mcuboot_map}
      CACHE INTERNAL "Board-scoped MCUboot flash map (Remappr §22)")
endif()

# radio_local_keyboard.conf's config slots, on a board that carves them only with it
# (radio_local.cmake).
include(${CMAKE_CURRENT_LIST_DIR}/radio_local.cmake)
remappr_radio_local_overlay("${${DEFAULT_IMAGE}_EXTRA_CONF_FILE}" "${BOARD}${BOARD_QUALIFIERS}"
                            _remappr_slots_overlay)
if(_remappr_slots_overlay)
  sysbuild_cache_set(VAR ${DEFAULT_IMAGE}_EXTRA_DTC_OVERLAY_FILE APPEND REMOVE_DUPLICATES
                     ${_remappr_slots_overlay})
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
