/*
 * Remappr node-bus HELLO payload + protocol-version negotiation (see
 * include/remappr/node_proto.h, §12/§36). Pure C, bounds-checked. HELLO travels
 * as the payload of a CONTROL frame; this file only (de)serializes that payload
 * and computes the highest common wire version.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/node_proto.h>

/* HELLO payload wire layout (little-endian):
 *   0  u16 proto_min
 *   2  u16 proto_max
 *   4  u32 caps
 *   8  u8  port_count
 *   9  u32 max_baud
 *   13 u8  uid_len
 *   14 uid_len bytes
 */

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
