/*
 * Remappr node-bus NODE_DESCRIPTOR serde (§12/§N4c): a relay telling the cluster
 * main WHO it just admitted. The join handshake gives the main a short-id request
 * but no identity — the descendant's HELLO stops at its parent — so a mode-A main
 * cannot map that node's INPUT_EVENTs to a cluster node. The relay closes the gap
 * by re-stating the child's HELLO upstream, tagged with the short-id the main
 * granted it. Pure C, bounds-checked; unit-tested and fuzzed on native_sim.
 *
 * The payload is a u16 short-id followed verbatim by the child's HELLO payload,
 * so the identity (UID) and the §N4c geometry tail need no second encoding and
 * stay in lockstep with the HELLO wire.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>
#include <remappr/byte_order.h>

int remappr_node_desc_encode(const struct remappr_node_desc *d, uint8_t *out,
			     size_t out_cap)
{
	int n;

	if (d == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_NODE_DESC_WIRE_MIN) {
		return REMAPPR_NP_ENOSPC;
	}

	wr_u16(&out[0], d->short_id);
	n = remappr_hello_encode(&d->hello, &out[2], out_cap - 2U);
	if (n < 0) {
		return n;
	}
	return n + 2;
}

int remappr_node_desc_decode(const uint8_t *in, size_t len,
			     struct remappr_node_desc *d)
{
	if (in == NULL || d == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_NODE_DESC_WIRE_MIN) {
		return REMAPPR_NP_ETOOSHORT;
	}

	d->short_id = rd_u16(&in[0]);
	return remappr_hello_decode(&in[2], len - 2U, &d->hello);
}
