# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_part_store_test)

# The store's cases need a part with a result; the other variant is an image
# with none, where the store is not built.
if(CONFIG_REMAPPR_PART_RESULTS)
  target_sources(app PRIVATE src/test_part_store.c)
else()
  target_sources(app PRIVATE src/test_no_results.c)
endif()
# The store's entry points are private to the subsystem.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr/part)
