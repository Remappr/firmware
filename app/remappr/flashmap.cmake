# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# REMAPPR_FLASHMAP entries to overlay files (sysbuild.cmake, and CMakeLists.txt
# on a build without sysbuild). An entry is either
#   - a file: anything with a '/' or ending in .overlay; a relative path is
#     taken from this app directory, or
#   - a name, <controller>[:<map>] (map defaults to "default"), looked up in
#     the boards catalog (west project remappr_boards) as
#     controllers/*/<controller>/flashmap/<map>.overlay.
# A name the catalog does not hold exactly once is an error, like an unknown
# BOARD: the firmware names no controller itself.

function(remappr_flashmap_files out)
  set(_files)
  foreach(_m ${ARGN})
    if(_m MATCHES "/" OR _m MATCHES "\\.overlay$")
      cmake_path(ABSOLUTE_PATH _m BASE_DIRECTORY ${CMAKE_CURRENT_FUNCTION_LIST_DIR} NORMALIZE)
      if(NOT EXISTS ${_m})
        message(FATAL_ERROR "REMAPPR_FLASHMAP: ${_m} not found")
      endif()
      list(APPEND _files ${_m})
      continue()
    endif()

    if(NOT _m MATCHES "^([A-Za-z0-9_.-]+)(:([A-Za-z0-9_.-]+))?$")
      message(FATAL_ERROR "REMAPPR_FLASHMAP: '${_m}' is neither a file nor <controller>[:<map>]")
    endif()
    set(_ctrl "${CMAKE_MATCH_1}")
    set(_map "${CMAKE_MATCH_3}")
    if(NOT _map)
      set(_map default)
    endif()

    # Set by Zephyr's module scan; before find_package(Zephyr) (no sysbuild)
    # it is not yet, so fall back to the west workspace layout.
    set(_root ${ZEPHYR_REMAPPR_BOARDS_MODULE_DIR})
    if(NOT _root)
      cmake_path(ABSOLUTE_PATH CMAKE_CURRENT_FUNCTION_LIST_DIR
                 OUTPUT_VARIABLE _root)
      cmake_path(APPEND _root ../../../modules/remappr-boards)
      cmake_path(NORMAL_PATH _root)
    endif()
    if(NOT EXISTS ${_root}/controllers)
      message(FATAL_ERROR "REMAPPR_FLASHMAP=${_m}: no boards catalog (west project "
                          "remappr_boards) at ${_root}; run `west update` or pass "
                          "-DZEPHYR_REMAPPR_BOARDS_MODULE_DIR=<path>")
    endif()

    file(GLOB _found "${_root}/controllers/*/${_ctrl}/flashmap/${_map}.overlay")
    list(LENGTH _found _n)
    if(NOT _n EQUAL 1)
      message(FATAL_ERROR "REMAPPR_FLASHMAP=${_m}: ${_n} matches for "
                          "${_root}/controllers/*/${_ctrl}/flashmap/${_map}.overlay "
                          "(need exactly 1): ${_found}")
    endif()
    list(APPEND _files ${_found})
  endforeach()
  set(${out} ${_files} PARENT_SCOPE)
endfunction()
