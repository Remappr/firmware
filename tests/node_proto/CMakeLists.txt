# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_node_proto_test)

target_sources(app PRIVATE
	src/test_crc.c
	src/test_cobs.c
	src/test_input_event.c
	src/test_control.c
	src/test_hello.c
	src/test_join.c
	src/test_forward.c
	src/test_txqueue.c
	src/test_fuzz.c
	src/test_golden.c
	src/test_election.c
	src/test_timesync.c
	src/test_config_sync.c
	src/test_route.c
	src/test_roster.c
	src/test_node_desc.c
	src/test_cluster_id.c
	src/test_cluster_latency.c
	src/test_rucp_relay.c
	src/test_fn_report.c
)
