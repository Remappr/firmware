# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
# The test LED strip's binding.
list(APPEND DTS_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../rgb_led)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_node_traces_test)

# The real keyboard node over a stubbed USB and BLE. Their symbols are set for
# this app only, so neither stack is built; what reads them (the host-link
# arbiter, the device runtime) is built here too.
set(FW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(NODE_DIR ${FW_DIR}/app/remappr/src/node)
set(DEVRT_DIR ${FW_DIR}/subsys/remappr/device_runtime)
set(LINK_DIR ${FW_DIR}/subsys/remappr/host_link)
set(RUN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../node_safe_mode/src)
file(GLOB function_sources CONFIGURE_DEPENDS ${NODE_DIR}/keyboard/*.c)
set(golden ${CMAKE_CURRENT_SOURCE_DIR}/golden)
if(CONFIG_REMAPPR_NODE_MOUSE) # a trackball: scripts and golden files of its own
	file(GLOB mouse_sources CONFIGURE_DEPENDS ${NODE_DIR}/mouse/*.c)
	list(APPEND function_sources ${mouse_sources})
	if(CONFIG_REMAPPR_NODE_JOYSTICK) # and gamepad controls
		file(GLOB joystick_sources CONFIGURE_DEPENDS ${NODE_DIR}/joystick/*.c)
		list(APPEND function_sources ${joystick_sources})
		dt_nodelabel(parent NODELABEL "parent_uart")
		if(parent) # that may be a member itself
			list(APPEND function_sources src/test_member_gamepad.c ${RUN_DIR}/parent.c)
			string(APPEND golden /member_gamepad)
		elseif(CONFIG_REMAPPR_NODE_BUS_FN_REPORT) # that takes its members' gamepads
			list(APPEND function_sources src/test_cluster_gamepad.c)
			string(APPEND golden /cluster_gamepad)
		else()
			list(APPEND function_sources src/test_gamepad.c)
			string(APPEND golden /gamepad)
		endif()
	else()
		list(APPEND function_sources src/test_composite.c)
		string(APPEND golden /composite)
	endif()
elseif(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) # a coordinator that takes positions
	list(APPEND function_sources src/test_cluster_positions.c)
	string(APPEND golden /cluster_positions)
elseif(CONFIG_REMAPPR_NODE_BUS_FN_REPORT) # one with only its members' gamepads
	list(APPEND function_sources src/test_members_gamepad.c)
	string(APPEND golden /members_gamepad)
elseif(CONFIG_REMAPPR_NODE_BUS) # a cluster's coordinator
	list(APPEND function_sources src/test_cluster.c)
	string(APPEND golden /cluster)
else()
	list(APPEND function_sources src/test_node_traces.c)
endif()
target_sources(app PRIVATE src/trace.c src/test_positions.c ${RUN_DIR}/node_run.c
	${NODE_DIR}/main.c ${NODE_DIR}/node_bringup.c ${NODE_DIR}/node_safe_mode.c
	${NODE_DIR}/node_input.c ${NODE_DIR}/node_sinks.c ${NODE_DIR}/node_lighting.c ${NODE_DIR}/engine/node_engine.c ${function_sources}
	${DEVRT_DIR}/device_runtime_control.c ${DEVRT_DIR}/device_runtime_input.c
	${DEVRT_DIR}/device_runtime_system.c
	${LINK_DIR}/host_link.c ${LINK_DIR}/host_link_sinks.c)
target_include_directories(app PRIVATE ${NODE_DIR} ${NODE_DIR}/keyboard ${RUN_DIR}
	${LINK_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/../config_blob/src)
target_compile_definitions(app PRIVATE CONFIG_REMAPPR_CONTROL_USB=1
	CONFIG_REMAPPR_DEVICE_RUNTIME=1 CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL=2
	CONFIG_REMAPPR_HID=1 CONFIG_REMAPPR_HID_MOUSE=1 CONFIG_REMAPPR_BLE=1
	CONFIG_REMAPPR_HOST_LINK=1 CONFIG_REMAPPR_HOST_LINK_REPLAY_MS=20
	CONFIG_REMAPPR_HOST_LINK_LOG_LEVEL=2
	TRACE_GOLDEN_DIR="${golden}")
if(CONFIG_REMAPPR_NODE_MOUSE)
	# The stubbed BLE link's shortest interval, which the pointer reads.
	target_compile_definitions(app PRIVATE CONFIG_BT_PERIPHERAL_PREF_MIN_INT=6)
endif()
if(CONFIG_REMAPPR_NODE_BUS)
	# The node bus and the cluster service are built as in an image, but for what
	# needs the symbols of the host-link arbiter and the uplink.
	target_sources(app PRIVATE src/member.c
		${FW_DIR}/subsys/remappr/cluster/cluster_coord.c
		${FW_DIR}/subsys/remappr/cluster/cluster_uplink.c)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_CLUSTER_UPLINK=1
		CONFIG_REMAPPR_CLUSTER_COORD=1)
	if(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		target_sources(app PRIVATE ${FW_DIR}/subsys/remappr/cluster/cluster_place.c)
	endif()
	if(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
		target_sources(app PRIVATE ${FW_DIR}/subsys/remappr/cluster/cluster_gamepad.c)
		zephyr_compile_definitions(CONFIG_REMAPPR_CLUSTER_GAMEPAD=1) # cluster.c too
		if(CONFIG_REMAPPR_NODE_JOYSTICK) # and sends its own, as a member
			# The forwarder and the bus ask for the uplink as well.
			zephyr_compile_definitions(CONFIG_REMAPPR_CLUSTER_UPLINK=1
				CONFIG_REMAPPR_CLUSTER_FWD_MOUSE=1
				CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD=1
				CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE=1)
		endif()
	endif()
endif()
if(CONFIG_REMAPPR_NODE_JOYSTICK OR CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	target_compile_definitions(app PRIVATE CONFIG_REMAPPR_HID_GAMEPAD=1)
endif()
target_sources(native_simulator INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/host.c)
target_link_options(native_simulator INTERFACE -Wl,--wrap=hwtimer_set_silent_ticks)
# The node owns main(); the test runs it in a thread of its own.
set_source_files_properties(${NODE_DIR}/main.c PROPERTIES
	COMPILE_DEFINITIONS main=node_main)
# The node's link-time list of functions.
zephyr_linker_sources(SECTIONS ${NODE_DIR}/node_sections.ld)
