# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_hid_interfaces_test)

# The real USB keyboard and its host-link sink over stubbed HID devices: the
# symbols are set for this app only, so no USB stack is built.
set(SUBSYS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../subsys/remappr)
target_sources(app PRIVATE src/test_hid_interfaces.c
	${SUBSYS_DIR}/hid/hid.c
	${SUBSYS_DIR}/host_link/host_link.c ${SUBSYS_DIR}/host_link/host_link_sinks.c)
target_include_directories(app PRIVATE ${SUBSYS_DIR}/host_link/include)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_LOG_LEVEL=2
	CONFIG_REMAPPR_HOST_LINK=1 CONFIG_REMAPPR_HOST_LINK_REPLAY_MS=20
	CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL=2)
if(NO_KEYBOARD)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_AUX=1 CONFIG_REMAPPR_HID_MOUSE=1)
else()
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID=1)
endif()
if(NONBLOCKING)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING=1
		CONFIG_REMAPPR_HID_SUBMIT_TIMEOUT_MS=5 CONFIG_USBD_HID_IN_BUF_COUNT=2)
endif()
