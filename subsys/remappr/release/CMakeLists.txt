# Remappr release build profile: configure-time checks (audit 2026-11 track F).
# SPDX-License-Identifier: Apache-2.0
#
# Runs in the application image when CONFIG_REMAPPR_RELEASE=y (the
# remappr-release snippet). It adds no sources. It stops a release build that
# would be signed with a key anyone holds, and it says when the image ships a
# control plane that any host can write to.
#
# The key checks read the image's CONFIG_MCUBOOT_SIGNATURE_KEY_FILE. Under
# sysbuild that value comes from SB_CONFIG_BOOT_SIGNATURE_KEY_FILE, the same
# value MCUboot builds its public key from, so checking it here covers both
# images and also covers a --no-sysbuild build.

set(_rel_tag "remappr-release")
# This file is <module>/subsys/remappr/release/CMakeLists.txt.
get_filename_component(_rel_module_dir "${CMAKE_CURRENT_LIST_DIR}/../../.." REALPATH)

# --- control plane ----------------------------------------------------------
if(CONFIG_REMAPPR_CONTROL AND NOT CONFIG_REMAPPR_CONTROL_AUTH)
  message(WARNING
    "${_rel_tag}: this image has the control protocol (CONFIG_REMAPPR_CONTROL) "
    "but no control auth (CONFIG_REMAPPR_CONTROL_AUTH). Any host can rewrite "
    "its config. Only keyboard_node wires auth today.")
endif()

# --- MCUboot signing key ----------------------------------------------------
if(NOT CONFIG_BOOTLOADER_MCUBOOT)
  message(WARNING
    "${_rel_tag}: ${BOARD} builds without MCUboot, so this image is not signed "
    "and the device boots any image written to it.")
  return()
endif()

if(CONFIG_MCUBOOT_GENERATE_UNSIGNED_IMAGE)
  message(FATAL_ERROR
    "${_rel_tag}: CONFIG_MCUBOOT_GENERATE_UNSIGNED_IMAGE=y. A release image must "
    "be signed.")
endif()

# Same resolution as zephyr/cmake/mcuboot.cmake: expand ${VAR} references, then
# a relative path is looked up in APPLICATION_CONFIG_DIR, then WEST_TOPDIR.
function(_remappr_release_resolve_key out_var raw)
  string(CONFIGURE "${raw}" path)
  if(NOT path STREQUAL "" AND NOT IS_ABSOLUTE "${path}")
    if(EXISTS "${APPLICATION_CONFIG_DIR}/${path}")
      set(path "${APPLICATION_CONFIG_DIR}/${path}")
    elseif(WEST_TOPDIR)
      set(path "${WEST_TOPDIR}/${path}")
    endif()
  endif()
  if(EXISTS "${path}")
    get_filename_component(path "${path}" REALPATH)
  endif()
  set(${out_var} "${path}" PARENT_SCOPE)
endfunction()

function(_remappr_release_check_key what raw)
  _remappr_release_resolve_key(path "${raw}")
  string(CONCAT how
    "Pass your own key, e.g. west build ... -S remappr-release -- "
    "-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\\\"/abs/path/key.pem\\\" "
    "(docs/dev/release-builds.md).")

  if(path STREQUAL "")
    message(FATAL_ERROR
      "${_rel_tag}: no ${what} is set (or the signature type is NONE). ${how}")
  endif()
  if(NOT EXISTS "${path}")
    message(FATAL_ERROR "${_rel_tag}: ${what} ${path} does not exist. ${how}")
  endif()

  # A key inside this repository is a committed key, or one a commit can pick up.
  string(FIND "${path}/" "${_rel_module_dir}/" in_repo)
  if(in_repo EQUAL 0)
    message(FATAL_ERROR
      "${_rel_tag}: ${what} ${path} is inside the firmware repository. Keep "
      "signing keys out of the tree. ${how}")
  endif()

  # MCUboot's root-*.pem / enc-*.pem are published: anyone can sign with them.
  if(DEFINED ZEPHYR_MCUBOOT_MODULE_DIR)
    get_filename_component(mcuboot_dir "${ZEPHYR_MCUBOOT_MODULE_DIR}" REALPATH)
    string(FIND "${path}/" "${mcuboot_dir}/" in_mcuboot)
    if(in_mcuboot EQUAL 0)
      if(CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY)
        message(WARNING
          "${_rel_tag}: ${what} is MCUboot's development key ${path} "
          "(CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY=y). Anyone can sign images for "
          "this bootloader. Compile check only: do not ship this image.")
        return()
      endif()
      message(FATAL_ERROR
        "${_rel_tag}: ${what} is MCUboot's development key ${path}. Anyone can "
        "sign images with it. ${how}")
    endif()
  endif()
  message(STATUS "${_rel_tag}: ${what}: ${path}")
endfunction()

# SB_CONFIG_BOOT_SIGNATURE_TYPE_NONE (hash check only) leaves the key empty, so
# the empty-key error below covers it too.
_remappr_release_check_key("MCUboot signing key (CONFIG_MCUBOOT_SIGNATURE_KEY_FILE)"
                           "${CONFIG_MCUBOOT_SIGNATURE_KEY_FILE}")

if(CONFIG_MCUBOOT_ENCRYPTION_KEY_FILE)
  _remappr_release_check_key("MCUboot encryption key (CONFIG_MCUBOOT_ENCRYPTION_KEY_FILE)"
                             "${CONFIG_MCUBOOT_ENCRYPTION_KEY_FILE}")
endif()
