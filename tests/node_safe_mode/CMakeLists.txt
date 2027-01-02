# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
# The test LED strip's binding.
list(APPEND DTS_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../rgb_led)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_node_safe_mode_test)

# The real node runtime and its function over a stubbed USB. The USB symbols are
# set for this app only, so the USB stack is not built; the device runtime is
# built here too, so that it polls the stubbed control interface.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(NODE_DIR ${FW_DIR}/app/remappr/src/node)
set(DEVRT_DIR ${FW_DIR}/subsys/remappr/device_runtime)
target_sources(app PRIVATE src/node_run.c
	${NODE_DIR}/main.c ${NODE_DIR}/node_bringup.c ${NODE_DIR}/node_safe_mode.c
	${NODE_DIR}/node_sinks.c ${NODE_DIR}/node_input.c
	${DEVRT_DIR}/device_runtime_control.c ${DEVRT_DIR}/device_runtime_input.c
	${DEVRT_DIR}/device_runtime_system.c)
target_sources_ifdef(CONFIG_REMAPPR_RGB_LED app PRIVATE ${NODE_DIR}/node_lighting.c)
target_sources_ifdef(CONFIG_REMAPPR_NODE_ENGINE app PRIVATE ${NODE_DIR}/engine/node_engine.c)
target_include_directories(app PRIVATE ${NODE_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_CONTROL_USB=1
	CONFIG_REMAPPR_DEVICE_RUNTIME=1 CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL=2)
# Only the function's own directory: each has a node_counts.h.
if(CONFIG_REMAPPR_NODE_JOYSTICK)
	target_include_directories(app PRIVATE ${NODE_DIR}/joystick)
	target_sources(app PRIVATE ${NODE_DIR}/joystick/joystick.c
		${NODE_DIR}/joystick/joystick_config.c ${NODE_DIR}/joystick/joystick_cal.c
		${NODE_DIR}/joystick/joystick_inputs.c)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_GAMEPAD=1)
else()
	target_include_directories(app PRIVATE ${NODE_DIR}/mouse)
	target_sources(app PRIVATE ${NODE_DIR}/mouse/mouse.c ${NODE_DIR}/mouse/mouse_config.c
		${NODE_DIR}/mouse/mouse_rate.c ${NODE_DIR}/mouse/mouse_sensor.c)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_MOUSE=1)
endif()
if(CONFIG_TEST_NODE_SINKS)
	target_sources(app PRIVATE src/test_node_sinks.c)
elseif(CONFIG_TEST_NODE_INPUTS)
	# The host-link arbiter is stubbed: it writes down what a host would get.
	target_sources(app PRIVATE src/test_node_inputs.c
		${CMAKE_CURRENT_SOURCE_DIR}/../node_traces/src/test_positions.c)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HOST_LINK=1)
	target_include_directories(app PRIVATE ${FW_DIR}/subsys/remappr/host_link/include)
elseif(CONFIG_TEST_NODE_MEDIA)
	# The real host-link arbiter and media interfaces, over stubbed HID devices.
	set(LINK_DIR ${FW_DIR}/subsys/remappr/host_link)
	target_sources(app PRIVATE src/test_node_media.c ${FW_DIR}/subsys/remappr/hid/hid.c
		${LINK_DIR}/host_link.c ${LINK_DIR}/host_link_sinks.c)
	target_compile_definitions(app PRIVATE
		$<IF:$<BOOL:${CONFIG_TEST_NODE_KEYS}>,CONFIG_REMAPPR_HID=1,CONFIG_REMAPPR_HID_AUX=1>
		CONFIG_REMAPPR_HID_LOG_LEVEL=2 CONFIG_REMAPPR_HOST_LINK=1
		CONFIG_REMAPPR_HOST_LINK_REPLAY_MS=20 CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL=2)
	target_include_directories(app PRIVATE ${LINK_DIR}/include)
elseif(CONFIG_TEST_NODE_MEMBER)
	# The real node bus, uplink and host-link arbiter. The test plays the coordinator.
	set(LINK_DIR ${FW_DIR}/subsys/remappr/host_link)
	target_sources(app PRIVATE src/test_node_member.c src/parent.c
		${FW_DIR}/subsys/remappr/cluster/cluster_uplink.c
		${LINK_DIR}/host_link.c ${LINK_DIR}/host_link_sinks.c)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HOST_LINK=1
		CONFIG_REMAPPR_HOST_LINK_REPLAY_MS=20 CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL=2)
	target_include_directories(app PRIVATE ${LINK_DIR}/include)
	# As the USB interface turns them on; the cluster service and the bus read them.
	zephyr_compile_definitions(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD=1
		CONFIG_REMAPPR_CLUSTER_UPLINK=1)
elseif(CONFIG_TEST_NODE_COORD)
	# The real node bus, coordinator service and host-link arbiter. The members are
	# those of tests/node_traces. The app's Kconfig turns the service on with the USB
	# keyboard interface, which is stubbed here.
	set(LINK_DIR ${FW_DIR}/subsys/remappr/host_link)
	set(TRACES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../node_traces/src)
	target_sources(app PRIVATE src/test_node_coord.c ${TRACES_DIR}/member.c
		${FW_DIR}/subsys/remappr/cluster/cluster_coord.c
		${FW_DIR}/subsys/remappr/cluster/cluster_uplink.c
		${LINK_DIR}/host_link.c ${LINK_DIR}/host_link_sinks.c)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID=1 CONFIG_REMAPPR_HOST_LINK=1
		CONFIG_REMAPPR_HOST_LINK_REPLAY_MS=20 CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL=2
		CONFIG_REMAPPR_CLUSTER_COORD=1)
	target_include_directories(app PRIVATE ${LINK_DIR}/include ${TRACES_DIR})
	# The forwarder and the bus read them too.
	zephyr_compile_definitions(CONFIG_REMAPPR_CLUSTER_UPLINK=1
		CONFIG_REMAPPR_CLUSTER_FWD_MOUSE=1)
else()
	target_sources(app PRIVATE src/test_node_safe_mode.c)
endif()
if(CONFIG_TEST_NODE_BLE)
	# The BLE glue is stubbed (test_node_sinks.c); the stack is not built.
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_BLE=1)
endif()
# The node owns main(); the test runs it in a thread of its own.
set_source_files_properties(${NODE_DIR}/main.c PROPERTIES
	COMPILE_DEFINITIONS main=node_main)
# The node's link-time list of functions.
zephyr_linker_sources(SECTIONS ${NODE_DIR}/node_sections.ld)
