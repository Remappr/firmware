# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# The keymap decoder of an image built without encoder and slider bindings
# (an image whose devicetree has neither): a blob that binds one is refused.
# Same cases as tests/config_blob's test_input_refusal.c, with the decoders off.

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_config_blob_no_inputs_test)

target_sources(app PRIVATE ../config_blob/src/test_input_refusal.c)
target_include_directories(app PRIVATE ../config_blob/src)
