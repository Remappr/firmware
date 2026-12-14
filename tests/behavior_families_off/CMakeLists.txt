# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# A keyboard built without any optional behavior family (lib/behavior/Kconfig):
# the push check refuses every family's behaviors and tables while the keymap
# decoder still loads them (the same cases as tests/config_blob's
# test_family_check.c, which accepts them there), refuses any macro call
# (test_macro_call_check.c at depth 0), and the engine treats a
# built-out behavior as a no-op
# (tests/behavior/src/test_families_off_engine.c, built only here). The sources
# live with their suites, so twister's suite scan finds both there.

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_behavior_families_off_test)

target_sources(app PRIVATE
	../config_blob/src/test_family_check.c
	../config_blob/src/test_macro_call_check.c
	../behavior/src/test_families_off_engine.c
)
target_include_directories(app PRIVATE ../config_blob/src ../behavior/src)
