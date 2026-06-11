/*
 * Remappr cluster config replication (see include/remappr/config_sync.h, §19).
 * Pure logic — the pull decision, CONFIG_SYNC serde and in-order chunk
 * reassembly. Blob validation is delegated to lib/config_blob; this file only
 * moves bytes. Unit-tested/fuzzed on native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <remappr/config_sync.h>

/* ---- little-endian field helpers ----------------------------------------- */

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* ---- pull decision (§19) ------------------------------------------------- */

enum remappr_cfgsync_verdict
remappr_cfgsync_compare(uint32_t local_version, uint32_t local_crc,
			uint32_t remote_version, uint32_t remote_crc)
{
	if (remote_version > local_version) {
		return REMAPPR_CFGSYNC_STALE;
	}
	if (remote_version == local_version && remote_crc != local_crc) {
		return REMAPPR_CFGSYNC_DIVERGED;
	}
	return REMAPPR_CFGSYNC_CURRENT;
}

/* ---- CONFIG_SYNC_REQ serde ----------------------------------------------- */

int remappr_cfgsync_req_encode(const struct remappr_cfgsync_req *r,
			       uint8_t *out, size_t out_cap)
{
	if (r == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_CFGSYNC_REQ_WIRE) {
		return REMAPPR_NP_ENOSPC;
	}
	wr_u32(&out[0], r->version);
	wr_u32(&out[4], r->offset);
	wr_u16(&out[8], r->max_len);
	return REMAPPR_CFGSYNC_REQ_WIRE;
}

int remappr_cfgsync_req_decode(const uint8_t *in, size_t len,
			       struct remappr_cfgsync_req *r)
{
	if (in == NULL || r == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_CFGSYNC_REQ_WIRE) {
		return REMAPPR_NP_ETOOSHORT;
	}
	r->version = rd_u32(&in[0]);
	r->offset  = rd_u32(&in[4]);
	r->max_len = rd_u16(&in[8]);
	return REMAPPR_NP_OK;
}

/* ---- CONFIG_SYNC_CHUNK serde --------------------------------------------- */

int remappr_cfgsync_chunk_encode(const struct remappr_cfgsync_chunk *c,
				 uint8_t *out, size_t out_cap)
{
	size_t total;

	if (c == NULL || out == NULL || (c->len > 0 && c->data == NULL)) {
		return REMAPPR_NP_EINVAL;
	}
	if (c->len > REMAPPR_CFGSYNC_CHUNK_MAX_DATA) {
		return REMAPPR_NP_ETOOLONG;
	}
	if (c->offset + c->len > c->total_len) {
		return REMAPPR_NP_EINVAL; /* chunk runs past the blob */
	}

	total = (size_t)REMAPPR_CFGSYNC_CHUNK_WIRE_MIN + c->len;
	if (out_cap < total) {
		return REMAPPR_NP_ENOSPC;
	}

	wr_u32(&out[0], c->version);
	wr_u32(&out[4], c->offset);
	wr_u32(&out[8], c->total_len);
	wr_u32(&out[12], c->blob_crc);
	wr_u16(&out[16], c->len);
	for (uint16_t i = 0; i < c->len; i++) {
		out[REMAPPR_CFGSYNC_CHUNK_WIRE_MIN + i] = c->data[i];
	}
	return (int)total;
}

int remappr_cfgsync_chunk_decode(const uint8_t *in, size_t len,
				 struct remappr_cfgsync_chunk *c)
{
	uint16_t data_len;

	if (in == NULL || c == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_CFGSYNC_CHUNK_WIRE_MIN) {
		return REMAPPR_NP_ETOOSHORT;
	}

	data_len = rd_u16(&in[16]);
	if (data_len > REMAPPR_CFGSYNC_CHUNK_MAX_DATA) {
		return REMAPPR_NP_ETOOLONG;
	}
	if (len < (size_t)REMAPPR_CFGSYNC_CHUNK_WIRE_MIN + data_len) {
		return REMAPPR_NP_ETOOSHORT;
	}

	c->version   = rd_u32(&in[0]);
	c->offset    = rd_u32(&in[4]);
	c->total_len = rd_u32(&in[8]);
	c->blob_crc  = rd_u32(&in[12]);
	c->len       = data_len;
	c->data      = (data_len > 0) ? &in[REMAPPR_CFGSYNC_CHUNK_WIRE_MIN] : NULL;

	if ((uint64_t)c->offset + c->len > c->total_len) {
		return REMAPPR_NP_EINVAL; /* chunk runs past the declared blob */
	}
	return REMAPPR_NP_OK;
}

/* ---- receiver reassembly ------------------------------------------------- */

void remappr_cfgsync_rx_init(struct remappr_cfgsync_rx *rx,
			     uint8_t *buf, uint32_t cap)
{
	if (rx == NULL) {
		return;
	}
	rx->buf = buf;
	rx->cap = cap;
	rx->version = 0;
	rx->total_len = 0;
	rx->blob_crc = 0;
	rx->received = 0;
	rx->active = false;
	rx->complete = false;
}

int remappr_cfgsync_rx_feed(struct remappr_cfgsync_rx *rx,
			    const struct remappr_cfgsync_chunk *c)
{
	if (rx == NULL || c == NULL || (c->len > 0 && c->data == NULL)) {
		return REMAPPR_CFGSYNC_RX_EINVAL;
	}

	/* (Re)start when there is no active transfer or the version changed. */
	if (!rx->active || rx->version != c->version) {
		if (c->total_len > rx->cap) {
			return REMAPPR_CFGSYNC_RX_ENOSPC;
		}
		rx->active = true;
		rx->complete = false;
		rx->version = c->version;
		rx->total_len = c->total_len;
		rx->blob_crc = c->blob_crc;
		rx->received = 0;
	}

	/* The blob's identity must be stable across its chunks. */
	if (c->total_len != rx->total_len || c->blob_crc != rx->blob_crc) {
		return REMAPPR_CFGSYNC_RX_EINVAL;
	}

	if (c->offset != rx->received) {
		/* Behind us = already stored; ahead = a gap to re-request. */
		return (c->offset < rx->received) ? REMAPPR_CFGSYNC_RX_DUP
						  : REMAPPR_CFGSYNC_RX_GAP;
	}
	if ((uint64_t)c->offset + c->len > rx->total_len) {
		return REMAPPR_CFGSYNC_RX_EINVAL;
	}
	if ((uint64_t)rx->received + c->len > rx->cap) {
		return REMAPPR_CFGSYNC_RX_ENOSPC;
	}

	if (c->len > 0) {
		memcpy(&rx->buf[rx->received], c->data, c->len);
		rx->received += c->len;
	}

	if (rx->received == rx->total_len) {
		rx->complete = true;
		return REMAPPR_CFGSYNC_RX_DONE;
	}
	return REMAPPR_CFGSYNC_RX_OK;
}

uint32_t remappr_cfgsync_rx_received(const struct remappr_cfgsync_rx *rx)
{
	return (rx != NULL) ? rx->received : 0;
}

bool remappr_cfgsync_rx_complete(const struct remappr_cfgsync_rx *rx)
{
	return (rx != NULL) && rx->complete;
}
