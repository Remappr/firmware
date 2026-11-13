/*
 * Remappr node-bus HELLO payload + protocol-version negotiation (see
 * include/remappr/node_proto.h, §12/§36). Pure C, bounds-checked. HELLO travels
 * as the payload of a CONTROL frame; this file only (de)serializes that payload
 * and computes the highest common wire version.
 *
 * SPDX-License-Identifier: Apache-2.0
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
 */

/* Where the slider tail starts: after the UID, and after the geometry tail
 * when the caps say one is there (whether or not its bytes made it). */
static size_t slider_tail_at(uint32_t caps, uint8_t uid_len)
{
	return (size_t)REMAPPR_HELLO_WIRE_MIN + uid_len +
	       (((caps & REMAPPR_NODE_CAP_GEOMETRY) != 0U) ? REMAPPR_HELLO_GEOM_WIRE : 0U);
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
	if (hello->has_geometry) {
		uint8_t *tail = &out[REMAPPR_HELLO_WIRE_MIN + hello->uid_len];

		tail[0] = hello->rows;
		tail[1] = hello->cols;
		wr_u16(&tail[2], hello->encoder_count);
		wr_u16(&tail[4], hello->pointer_count);
	}
	if (hello->has_sliders) {
		out[len - REMAPPR_HELLO_SLIDER_WIRE] = hello->slider_count;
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
	const size_t st = slider_tail_at(hello->caps, uid_len);

	hello->has_sliders  = false;
	hello->slider_count = 0;
	if ((hello->caps & REMAPPR_NODE_CAP_SLIDERS) != 0U &&
	    len >= st + REMAPPR_HELLO_SLIDER_WIRE) {
		hello->has_sliders  = true;
		hello->slider_count = in[st];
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
