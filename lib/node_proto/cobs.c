/*
 * Remappr node-bus COBS framing — Consistent Overhead Byte Stuffing over the
 * 0x00 delimiter (see lib/node_proto/include/remappr/node_proto.h, §12). Pure C over flat byte
 * buffers (Zephyr's cobs.h is net_buf-based and not host-fuzzable); fully
 * bounds-checked so remappr_cobs_decode() is safe on arbitrary wire input.
 *
 * Encoding replaces every 0x00 in the source with a code byte that gives the
 * distance to the next 0x00 (or end), so the encoded stream is delimiter-free
 * and one trailing 0x00 marks the frame boundary. A run longer than 254 bytes
 * inserts a 0xFF code that does NOT consume a source zero.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>

size_t remappr_cobs_max_encoded_len(size_t len)
{
	/* One leading code byte, plus one extra overhead byte per 254-byte run. */
	return len + len / 254 + 1;
}

int remappr_cobs_encode(const uint8_t *src, size_t src_len,
			uint8_t *dst, size_t dst_cap)
{
	if (src == NULL || dst == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (dst_cap < remappr_cobs_max_encoded_len(src_len)) {
		return REMAPPR_NP_ENOSPC;
	}

	size_t code_pos = 0;   /* index of the pending code byte in dst */
	size_t out = 1;        /* dst[0] reserved for the first code */
	uint8_t code = 1;      /* 1 + number of non-zero bytes since last code */

	for (size_t i = 0; i < src_len; i++) {
		if (src[i] != 0x00) {
			dst[out++] = src[i];
			code++;
			if (code != 0xFF) {
				continue;
			}
		}
		/* Emit the code (either at a zero, or a full 254-run). */
		dst[code_pos] = code;
		code_pos = out++;
		code = 1;
	}
	dst[code_pos] = code;

	return (int)out;
}

int remappr_cobs_decode(const uint8_t *src, size_t src_len,
			uint8_t *dst, size_t dst_cap)
{
	if (src == NULL || dst == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (src_len == 0) {
		return REMAPPR_NP_EBADFRAME;
	}

	size_t in = 0;
	size_t out = 0;

	while (in < src_len) {
		uint8_t code = src[in++];

		if (code == 0x00) {
			/* A delimiter inside the payload is a framing error. */
			return REMAPPR_NP_EBADFRAME;
		}

		uint8_t run = (uint8_t)(code - 1);

		if ((size_t)run > src_len - in) {
			return REMAPPR_NP_EBADFRAME; /* run overruns input */
		}
		if ((size_t)run > dst_cap - out) {
			return REMAPPR_NP_ENOSPC;
		}

		for (uint8_t k = 0; k < run; k++) {
			dst[out++] = src[in++];
		}

		/* A code < 0xFF implies a trailing zero, except at the very end. */
		if (code != 0xFF && in < src_len) {
			if (out >= dst_cap) {
				return REMAPPR_NP_ENOSPC;
			}
			dst[out++] = 0x00;
		}
	}

	return (int)out;
}
