# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# crc.c now lives in lib/crc (shared with spi_link); pulled in via select REMAPPR_CRC.
zephyr_library_sources(node_proto.c cobs.c hello.c join.c forward.c txqueue.c
			election.c timesync.c config_sync.c route.c roster.c
			node_desc.c cluster_id.c rucp_relay.c cluster_latency.c
			input_motion.c fn_report.c)
