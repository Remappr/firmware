# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# A keyboard that starts from no behaviors and chooses a few
# (CONFIG_REMAPPR_BH_<NAME>): the chosen packages pass their own tests, every
# behavior left out does nothing (tests/behavior/src/test_nothing_stuck.c), an
# alias pulls in its target, and a family with no chosen behavior is not built.
# The sources live with their suites, so twister's suite scan finds them there.

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_behavior_selection_test)

file(GLOB package_tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../../behaviors/*/test.c)
foreach(test ${package_tests})
  get_filename_component(package ${test} DIRECTORY)
  get_filename_component(package ${package} NAME)
  string(TOUPPER ${package} package)
  if(CONFIG_REMAPPR_BH_${package})
    target_sources(app PRIVATE ${test})
  endif()
endforeach()
target_sources(app PRIVATE
	../behavior/src/test_nothing_stuck.c
	../behavior/src/test_selection.c
)
target_include_directories(app PRIVATE ../behavior/src)
