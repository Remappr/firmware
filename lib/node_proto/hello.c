/*
 * Remappr node-bus HELLO payload + protocol-version negotiation (see
 * lib/node_proto/include/remappr/node_proto.h, §12/§36). Pure C, bounds-checked. HELLO travels
 * as the payload of a CONTROL frame; this file only (de)serializes that payload
 * and computes the highest common wire version.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>
#include <remappr/byte_order.h>

/* HELLO payload wire layout (little-endian):
 *   0  u16 proto_min
 *   2  u16 proto_max
 *   4  u32 caps
 *   8  u8  port_count
 *   9  u32 max_baud
 *   13 u8  uid_len
 *   14 uid_len bytes
 *
 * §N4c self-describing join — optional geometry tail, appended after the UID and
 * present iff the sender set REMAPPR_NODE_CAP_GEOMETRY (REMAPPR_HELLO_GEOM_WIRE
 * bytes). Append-only: a reader gates on the cap bit, and a short/absent tail
 * decodes as "no geometry" rather than as zero rows/cols.
 *
 *   14+uid_len u8  rows
 *   15+uid_len u8  cols
 *   16+uid_len u16 encoder_count
 *   18+uid_len u16 pointer_count
 *
 * Slider tail (slider cluster proposal A2), present iff the sender set
 * REMAPPR_NODE_CAP_SLIDERS, right after the geometry tail (or the UID when the
 * sender has no geometry bit):
 *
 *   +0 u8 slider_count
 *
 * Cluster tail (§9.3), present iff REMAPPR_NODE_CAP_CLUSTER_ID, after the slider
 * tail:
 *
 *   +0  u64 cluster_id
 *   +8  u8  id_source
 *   +9  u32 function_bits
 *   +13 u8  fw_major, u8 fw_minor, u8 fw_patch
 *
 * Side tail, present iff REMAPPR_NODE_CAP_SIDE, after the cluster tail:
 *
 *   +0 u8 side
 *   +1 u8 side_source
 */

/* The tails in wire order, each gated by its cap bit. */
static const struct {
	uint32_t cap;
	uint8_t  len;
} hello_tails[] = {
	{REMAPPR_NODE_CAP_GEOMETRY, REMAPPR_HELLO_GEOM_WIRE},
	{REMAPPR_NODE_CAP_SLIDERS, REMAPPR_HELLO_SLIDER_WIRE},
	{REMAPPR_NODE_CAP_CLUSTER_ID, REMAPPR_HELLO_CLUSTER_WIRE},
	{REMAPPR_NODE_CAP_SIDE, REMAPPR_HELLO_SIDE_WIRE},
};

/* Where the tail gated by @p cap starts: after the UID and every earlier tail
 * the caps say is there (whether or not its bytes made it). */
static size_t tail_at(uint32_t caps, uint8_t uid_len, uint32_t cap)
{
	size_t at = (size_t)REMAPPR_HELLO_WIRE_MIN + uid_len;

	for (size_t i = 0; i < sizeof(hello_tails) / sizeof(hello_tails[0]) &&
			   hello_tails[i].cap != cap; i++) {
		if ((caps & hello_tails[i].cap) != 0U) {
			at += hello_tails[i].len;
		}
	}
	return at;
}

static void wr_u64(uint8_t *p, uint64_t v)
{
	wr_u32(&p[0], (uint32_t)v);
	wr_u32(&p[4], (uint32_t)(v >> 32));
}

static uint64_t rd_u64(const uint8_t *p)
{
	return (uint64_t)rd_u32(&p[0]) | ((uint64_t)rd_u32(&p[4]) << 32);
}


int remappr_hello_encode(const struct remappr_hello *hello,
			 uint8_t *out, size_t out_cap)
{
	size_t len;

	if (hello == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (hello->uid_len > REMAPPR_HELLO_UID_MAX) {
		return REMAPPR_NP_EINVAL;
	}
	if (hello->proto_min > hello->proto_max) {
		return REMAPPR_NP_EINVAL;
	}

	len = (size_t)REMAPPR_HELLO_WIRE_MIN + hello->uid_len;
	if (hello->has_geometry) {
		len += REMAPPR_HELLO_GEOM_WIRE;
	}
	if (hello->has_sliders) {
		len += REMAPPR_HELLO_SLIDER_WIRE;
	}
	if (hello->has_cluster) {
		len += REMAPPR_HELLO_CLUSTER_WIRE;
	}
	if (hello->has_side) {
		len += REMAPPR_HELLO_SIDE_WIRE;
	}
	if (out_cap < len) {
		return REMAPPR_NP_ENOSPC;
	}

	wr_u16(&out[0], hello->proto_min);
	wr_u16(&out[2], hello->proto_max);
	wr_u32(&out[4], hello->caps);
	out[8] = hello->port_count;
	wr_u32(&out[9], hello->max_baud);
	out[13] = hello->uid_len;
	for (uint8_t i = 0; i < hello->uid_len; i++) {
		out[REMAPPR_HELLO_WIRE_MIN + i] = hello->uid[i];
	}
	uint8_t *tail = &out[REMAPPR_HELLO_WIRE_MIN + hello->uid_len];

	if (hello->has_geometry) {
		tail[0] = hello->rows;
		tail[1] = hello->cols;
		wr_u16(&tail[2], hello->encoder_count);
		wr_u16(&tail[4], hello->pointer_count);
		tail += REMAPPR_HELLO_GEOM_WIRE;
	}
	if (hello->has_sliders) {
		tail[0] = hello->slider_count;
		tail += REMAPPR_HELLO_SLIDER_WIRE;
	}
	if (hello->has_cluster) {
		wr_u64(&tail[0], hello->cluster_id);
		tail[8] = hello->id_source;
		wr_u32(&tail[9], hello->function_bits);
		tail[13] = hello->fw_major;
		tail[14] = hello->fw_minor;
		tail[15] = hello->fw_patch;
		tail += REMAPPR_HELLO_CLUSTER_WIRE;
	}
	if (hello->has_side) {
		tail[0] = hello->side;
		tail[1] = hello->side_source;
	}

	return (int)len;
}

int remappr_hello_decode(const uint8_t *in, size_t len,
			 struct remappr_hello *hello)
{
	uint8_t uid_len;

	if (in == NULL || hello == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_HELLO_WIRE_MIN) {
		return REMAPPR_NP_ETOOSHORT;
	}

	uid_len = in[13];
	if (uid_len > REMAPPR_HELLO_UID_MAX) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < (size_t)REMAPPR_HELLO_WIRE_MIN + uid_len) {
		return REMAPPR_NP_ETOOSHORT;
	}

	hello->proto_min  = rd_u16(&in[0]);
	hello->proto_max  = rd_u16(&in[2]);
	hello->caps       = rd_u32(&in[4]);
	hello->port_count = in[8];
	hello->max_baud   = rd_u32(&in[9]);
	hello->uid_len    = uid_len;
	for (uint8_t i = 0; i < uid_len; i++) {
		hello->uid[i] = in[REMAPPR_HELLO_WIRE_MIN + i];
	}
	/* Zero the unused tail so callers can compare uid[] deterministically. */
	for (uint8_t i = uid_len; i < REMAPPR_HELLO_UID_MAX; i++) {
		hello->uid[i] = 0;
	}

	/* §N4c geometry tail: only when the sender advertises the capability AND the
	 * bytes are all present. A peer without the bit, or a truncated frame, leaves
	 * has_geometry false with the fields zeroed — a reader can never mistake a
	 * missing tail for a node that declares a 0x0 matrix. */
	hello->has_geometry  = false;
	hello->rows          = 0;
	hello->cols          = 0;
	hello->encoder_count = 0;
	hello->pointer_count = 0;
	if ((hello->caps & REMAPPR_NODE_CAP_GEOMETRY) != 0U &&
	    len >= (size_t)REMAPPR_HELLO_WIRE_MIN + uid_len + REMAPPR_HELLO_GEOM_WIRE) {
		const uint8_t *tail = &in[REMAPPR_HELLO_WIRE_MIN + uid_len];

		hello->has_geometry  = true;
		hello->rows          = tail[0];
		hello->cols          = tail[1];
		hello->encoder_count = rd_u16(&tail[2]);
		hello->pointer_count = rd_u16(&tail[4]);
	}

	/* Slider tail: the same rule — the bit AND the byte, else none. */
	const size_t st = tail_at(hello->caps, uid_len, REMAPPR_NODE_CAP_SLIDERS);

	hello->has_sliders  = false;
	hello->slider_count = 0;
	if ((hello->caps & REMAPPR_NODE_CAP_SLIDERS) != 0U &&
	    len >= st + REMAPPR_HELLO_SLIDER_WIRE) {
		hello->has_sliders  = true;
		hello->slider_count = in[st];
	}

	/* Cluster and side tails: the same rule. */
	const size_t ct = tail_at(hello->caps, uid_len, REMAPPR_NODE_CAP_CLUSTER_ID);

	hello->has_cluster = (hello->caps & REMAPPR_NODE_CAP_CLUSTER_ID) != 0U &&
			     len >= ct + REMAPPR_HELLO_CLUSTER_WIRE;
	hello->cluster_id = hello->has_cluster ? rd_u64(&in[ct]) : 0U;
	hello->id_source = hello->has_cluster ? in[ct + 8U] : 0U;
	hello->function_bits = hello->has_cluster ? rd_u32(&in[ct + 9U]) : 0U;
	hello->fw_major = hello->has_cluster ? in[ct + 13U] : 0U;
	hello->fw_minor = hello->has_cluster ? in[ct + 14U] : 0U;
	hello->fw_patch = hello->has_cluster ? in[ct + 15U] : 0U;

	const size_t sd = tail_at(hello->caps, uid_len, REMAPPR_NODE_CAP_SIDE);

	hello->has_side = (hello->caps & REMAPPR_NODE_CAP_SIDE) != 0U &&
			  len >= sd + REMAPPR_HELLO_SIDE_WIRE;
	hello->side = hello->has_side ? in[sd] : 0xFFU;
	hello->side_source = hello->has_side ? in[sd + 1U] : 0U;

	if (hello->proto_min > hello->proto_max) {
		return REMAPPR_NP_EINVAL;
	}
	return REMAPPR_NP_OK;
}

int remappr_proto_negotiate(uint16_t local_min, uint16_t local_max,
			    uint16_t remote_min, uint16_t remote_max)
{
	uint16_t lo = (local_min > remote_min) ? local_min : remote_min;
	uint16_t hi = (local_max < remote_max) ? local_max : remote_max;

	if (local_min > local_max || remote_min > remote_max) {
		return REMAPPR_NP_EINVAL;
	}
	if (lo > hi) {
		return REMAPPR_NP_EVERSION; /* no overlap — caller goes IDLE (§36) */
	}
	return (int)hi; /* highest common version */
}
