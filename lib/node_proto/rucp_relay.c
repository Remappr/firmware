// pattern-check: skip — pure bounds-checked serde of one frozen wire payload.
/*
 * §7.3 RUCP relay payload codec (lib/node_proto/include/remappr/node_proto_msg.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/byte_order.h>
#include <remappr/node_proto.h>

static bool relay_valid(uint8_t kind, size_t frame_len)
{
	return (kind == REMAPPR_RUCP_RELAY_REQ || kind == REMAPPR_RUCP_RELAY_REPLY) &&
	       frame_len >= 1U && frame_len <= REMAPPR_RUCP_RELAY_FRAME_MAX;
}

int remappr_rucp_relay_encode(const struct remappr_rucp_relay *r, uint8_t *out,
			      size_t out_cap)
{
	if (r == NULL || out == NULL || r->frame == NULL ||
	    !relay_valid(r->kind, r->frame_len)) {
		return REMAPPR_NP_EINVAL;
	}
	const size_t len = REMAPPR_RUCP_RELAY_HDR_LEN + r->frame_len;

	if (out_cap < len) {
		return REMAPPR_NP_ENOSPC;
	}
	wr_u16(&out[0], r->target);
	wr_u16(&out[2], r->origin);
	out[4] = r->kind;
	memcpy(&out[REMAPPR_RUCP_RELAY_HDR_LEN], r->frame, r->frame_len);
	return (int)len;
}

int remappr_rucp_relay_decode(const uint8_t *in, size_t len, struct remappr_rucp_relay *r)
{
	if (in == NULL || r == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_RUCP_RELAY_HDR_LEN + 1U) {
		return REMAPPR_NP_ETOOSHORT;
	}
	const size_t frame_len = len - REMAPPR_RUCP_RELAY_HDR_LEN;

	if (!relay_valid(in[4], frame_len)) {
		return REMAPPR_NP_EINVAL;
	}
	r->target = rd_u16(&in[0]);
	r->origin = rd_u16(&in[2]);
	r->kind = in[4];
	r->frame = &in[REMAPPR_RUCP_RELAY_HDR_LEN];
	r->frame_len = (uint8_t)frame_len;
	return REMAPPR_NP_OK;
}
