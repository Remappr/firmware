# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(node_proto.c cobs.c crc.c hello.c join.c forward.c txqueue.c
			election.c timesync.c config_sync.c route.c)
