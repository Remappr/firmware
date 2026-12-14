# Remappr release build profile: configure-time checks (audit 2026-11 track F).
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# Runs in the application image when CONFIG_REMAPPR_RELEASE=y (the
# remappr-release snippet). It adds no sources. It stops a release build that
# allows legacy BLE pairing, has no watchdog, has a shell, has control auth off
# in an app that wires it, or would be signed with a key anyone holds. It warns
# when the image ships a control plane its app has no auth for.
#
# The key checks read the image's CONFIG_MCUBOOT_SIGNATURE_KEY_FILE. Under
# sysbuild that value comes from SB_CONFIG_BOOT_SIGNATURE_KEY_FILE, the same
# value MCUboot builds its public key from, so checking it here covers both
# images and also covers a --no-sysbuild build.

set(_rel_tag "remappr-release")
# This file is <module>/subsys/remappr/release/CMakeLists.txt.
get_filename_component(_rel_module_dir "${CMAKE_CURRENT_LIST_DIR}/../../.." REALPATH)

# Each rule below is an error, not a Kconfig dependency: kconfig.py only warns
# when an assignment does not take, so a dependency would let a fragment turn
# the profile off without stopping the build.

# --- BLE pairing ------------------------------------------------------------
if(CONFIG_BT_SMP AND NOT CONFIG_BT_SMP_SC_PAIR_ONLY)
  message(FATAL_ERROR
    "${_rel_tag}: CONFIG_BT_SMP_SC_PAIR_ONLY is off, so the device accepts BLE "
    "legacy pairing. A release build pairs over LE Secure Connections only. "
    "Remove the fragment that sets CONFIG_BT_SMP_SC_PAIR_ONLY=n.")
endif()

# --- watchdog ---------------------------------------------------------------
# CONFIG_REMAPPR_WATCHDOG depends on an enabled watchdog0 devicetree alias, so
# on a board without one it resolves to n with only a warning.
if(NOT CONFIG_REMAPPR_WATCHDOG)
  message(FATAL_ERROR
    "${_rel_tag}: CONFIG_REMAPPR_WATCHDOG is off. It needs the devicetree alias "
    "watchdog0 pointing at an enabled watchdog node. Enable that node in the "
    "board's devicetree overlay (for example &iwdg { status = \"okay\"; };), or "
    "remove the fragment that sets CONFIG_REMAPPR_WATCHDOG=n.")
endif()

# --- shell ------------------------------------------------------------------
if(CONFIG_SHELL)
  message(FATAL_ERROR
    "${_rel_tag}: CONFIG_SHELL is on. A shell on a release image can inject "
    "keys and poke registers. Remove the fragment that enables it (the HIL "
    "fragments under tests/hil/ do).")
endif()

# --- control plane ----------------------------------------------------------
if(CONFIG_REMAPPR_CONTROL AND CONFIG_REMAPPR_CONTROL_AUTH_WIRED AND
   (NOT CONFIG_REMAPPR_CONTROL_AUTH OR NOT CONFIG_REMAPPR_CONTROL_AUTH_SVC))
  message(FATAL_ERROR
    "${_rel_tag}: this app wires control auth (CONFIG_REMAPPR_CONTROL_AUTH_WIRED) "
    "but CONFIG_REMAPPR_CONTROL_AUTH or CONFIG_REMAPPR_CONTROL_AUTH_SVC is off, "
    "so any host can rewrite the config. _SVC also needs CONFIG_SETTINGS. "
    "Remove the fragment that turns them off.")
endif()
if(CONFIG_REMAPPR_CONTROL AND NOT CONFIG_REMAPPR_CONTROL_AUTH_WIRED)
  message(WARNING
    "${_rel_tag}: this image has the control protocol (CONFIG_REMAPPR_CONTROL) "
    "but its app does not wire control auth, so any host can rewrite its "
    "config. The node images (keyboard_node, mouse, joystick) wire auth "
    "through the device runtime; the dongle does not yet.")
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

  # Published development keys: this repo's keys/dev/ (the default of every
  # MCUboot build) and MCUboot's root-*.pem / enc-*.pem. Anyone can sign with them.
  set(dev_dirs "${_rel_module_dir}/keys/dev")
  if(DEFINED ZEPHYR_MCUBOOT_MODULE_DIR)
    get_filename_component(mcuboot_dir "${ZEPHYR_MCUBOOT_MODULE_DIR}" REALPATH)
    list(APPEND dev_dirs "${mcuboot_dir}")
  endif()
  foreach(dev_dir ${dev_dirs})
    string(FIND "${path}/" "${dev_dir}/" in_dev)
    if(in_dev EQUAL 0)
      if(CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY)
        message(WARNING
          "${_rel_tag}: ${what} is the development key ${path} "
          "(CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY=y). Anyone can sign images for "
          "this bootloader. Compile check only: do not ship this image.")
        return()
      endif()
      message(FATAL_ERROR
        "${_rel_tag}: ${what} is the development key ${path}. Anyone can "
        "sign images with it. ${how}")
    endif()
  endforeach()

  # Any other key inside this repository is a committed key, or one a commit
  # can pick up.
  string(FIND "${path}/" "${_rel_module_dir}/" in_repo)
  if(in_repo EQUAL 0)
    message(FATAL_ERROR
      "${_rel_tag}: ${what} ${path} is inside the firmware repository. Keep "
      "signing keys out of the tree. ${how}")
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
