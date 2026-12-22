# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_node_safe_mode_test)

# The real node runtime and mouse over a stubbed USB. The USB symbols are set
# for this app only, so the USB stack is not built; the device runtime is built
# here too, so that it polls the stubbed control interface.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(NODE_DIR ${FW_DIR}/app/remappr/src/node)
set(DEVRT_DIR ${FW_DIR}/subsys/remappr/device_runtime)
target_sources(app PRIVATE src/test_node_safe_mode.c
	${NODE_DIR}/main.c ${NODE_DIR}/node_bringup.c ${NODE_DIR}/node_safe_mode.c
	${NODE_DIR}/mouse/mouse.c ${NODE_DIR}/mouse/mouse_config.c
	${NODE_DIR}/mouse/mouse_rate.c ${NODE_DIR}/mouse/mouse_sensor.c
	${DEVRT_DIR}/device_runtime_control.c ${DEVRT_DIR}/device_runtime_input.c
	${DEVRT_DIR}/device_runtime_system.c)
target_include_directories(app PRIVATE ${NODE_DIR} ${NODE_DIR}/mouse
	${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_MOUSE=1
	CONFIG_REMAPPR_CONTROL_USB=1 CONFIG_REMAPPR_DEVICE_RUNTIME=1
	CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL=2)
# The node owns main(); the test runs it in a thread of its own.
set_source_files_properties(${NODE_DIR}/main.c PROPERTIES
	COMPILE_DEFINITIONS main=node_main)
