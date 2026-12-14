/*
 * Remappr node-bus wire codec — framing, CRC and byte-exact (de)serialization
 * for the USART node bus (architecture plan §11/§12). Pure C, no Zephyr
 * dependency, fully bounds-checked, so it is the fuzzable "wire gate" that the
 * node-bus glue (subsys/remappr/node_bus, §11) and the cluster simulator
 * (tools/cluster_sim, §35) both build on.
 *
 * Two packet classes share one framing pipeline:
 *
 *   INPUT_EVENT (fast path, §12): 6-byte record, CRC-8/CCITT, fire-and-forget.
 *   CONTROL     (slow path, §12): 14-byte header + payload (<=128), CRC-16/CCITT.
 *                                 Not ACKed: an exchange that must complete (the
 *                                 §19 config pull) re-requests on its own.
 *
 * On the wire every frame is:  record || CRC  -> COBS  -> 0x00 delimiter.
 *
 * Serialization rule (§12): wire formats are byte-layout specs, little-endian,
 * written/read field-by-field. Structs are NEVER cast or memcpy'd to the wire —
 * that is how padding/ABI drift bugs happen. The decoded structs below are host
 * representations only; CI freezes the wire layout with golden fixtures and
 * offset asserts (§35).
 *
 * The CRC algorithms are bit-compatible with Zephyr's crc8_ccitt()/crc16_ccitt()
 * so the on-target bus may use either implementation interchangeably.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_PROTO_H_
#define REMAPPR_NODE_PROTO_H_

/* Umbrella header: the node-bus protocol is split into the pure wire codec
 * (node_proto_msg.h) and the runtime FSMs/queues (node_proto_state.h). Include
 * this for the full API; include a sub-header to depend on just one half. */
#include <remappr/node_proto_msg.h>
#include <remappr/node_proto_state.h>

#endif /* REMAPPR_NODE_PROTO_H_ */
