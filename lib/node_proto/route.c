/*
 * Remappr short-ID allocation serde (see include/remappr/node_route.h, §11/§12).
 * Pure, fully bounds-checked little-endian (de)serialization of the ROUTE_UPDATE
 * control payload — unit-tested and fuzzed on native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/node_route.h>

static void wr_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static size_t wire_len(uint8_t kind)
{
	switch (kind) {
	case REMAPPR_ROUTE_REQUEST: return REMAPPR_ROUTE_REQUEST_WIRE;
	case REMAPPR_ROUTE_GRANT:   return REMAPPR_ROUTE_GRANT_WIRE;
	default:                    return 0;
	}
}

int remappr_route_encode(const struct remappr_route_update *r, uint8_t *out,
			 size_t out_cap)
{
	if (r == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}

	size_t n = wire_len(r->kind);

	if (n == 0) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < n) {
		return REMAPPR_NP_ENOSPC;
	}

	out[0] = r->kind;
	wr_u16(&out[1], r->origin_node_id);
	out[3] = r->nonce;
	if (r->kind == REMAPPR_ROUTE_GRANT) {
		wr_u16(&out[4], r->short_id);
	}
	return (int)n;
}

int remappr_route_decode(const uint8_t *in, size_t len,
			 struct remappr_route_update *r)
{
	if (in == NULL || r == NULL || len < 1) {
		return REMAPPR_NP_EINVAL;
	}

	size_t n = wire_len(in[0]);

	if (n == 0 || len != n) {
		return REMAPPR_NP_EINVAL;
	}

	r->kind = in[0];
	r->origin_node_id = rd_u16(&in[1]);
	r->nonce = in[3];
	r->short_id = r->kind == REMAPPR_ROUTE_GRANT ? rd_u16(&in[4]) : 0;
	return REMAPPR_NP_OK;
}
