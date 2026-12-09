# SPDX-License-Identifier: Apache-2.0
#
# The flash config store that radio_local_keyboard.conf (and ble_peer.conf,
# §8.5) turns on needs the config_a / config_b slots. A board whose own overlay carves none (its store is off
# without the fragment) gets them from radio_local/<board>.overlay, applied
# only with that fragment, so a build with the store off reserves no slots
# (invariant 1 of docs/universal-device-model.md).
#
# Included from CMakeLists.txt (plain builds, where EXTRA_CONF_FILE is a cache
# variable) and from sysbuild.cmake (where it is <image>_EXTRA_CONF_FILE).

# Set @p out_var to the slot overlay for @p board ("board[/qualifiers]") when
# @p conf_files names radio_local_keyboard.conf or ble_peer.conf and the board
# has one, else to "".
function(remappr_radio_local_overlay conf_files board out_var)
  set(${out_var} "" PARENT_SCOPE)
  if(NOT "${conf_files}" MATCHES "(radio_local_keyboard|ble_peer)\\.conf")
    return()
  endif()
  string(REGEX REPLACE "@[^/]*" "" name "${board}")
  string(REPLACE "/" "_" name "${name}")
  set(overlay ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/radio_local/${name}.overlay)
  if(EXISTS ${overlay})
    set(${out_var} ${overlay} PARENT_SCOPE)
  endif()
endfunction()
