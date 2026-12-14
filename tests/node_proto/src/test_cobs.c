/*
 * node_proto COBS — round-trip identity, the 0x00 / 254-run edge cases, and
 * bounds behaviour on malformed or undersized buffers (§12).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_proto.h>

/* Encode then decode @src and assert the result is identical. */
static void roundtrip(const uint8_t *src, size_t n)
{
	uint8_t enc[600];
	uint8_t dec[600];
	int e, d;

	e = remappr_cobs_encode(src, n, enc, sizeof(enc));
	zassert_true(e > 0, "encode failed (%d) for len %zu", e, n);
	zassert_true((size_t)e <= remappr_cobs_max_encoded_len(n),
		     "encode exceeded max bound");

	/* The encoded stream must be delimiter-free. */
	for (int i = 0; i < e; i++) {
		zassert_not_equal(enc[i], REMAPPR_FRAME_DELIMITER,
				  "encoded byte %d is the delimiter", i);
	}

	d = remappr_cobs_decode(enc, (size_t)e, dec, sizeof(dec));
	zassert_equal(d, (int)n, "decode len %d != %zu", d, n);
	zassert_mem_equal(dec, src, n, "round-trip payload mismatch");
}

ZTEST(node_proto_cobs, test_roundtrip_empty)
{
	roundtrip((const uint8_t *)"", 0);
}

ZTEST(node_proto_cobs, test_roundtrip_no_zeros)
{
	const uint8_t buf[] = {0x11, 0x22, 0x33, 0x44, 0x55};

	roundtrip(buf, sizeof(buf));
}

ZTEST(node_proto_cobs, test_roundtrip_all_zeros)
{
	uint8_t buf[64];

	memset(buf, 0x00, sizeof(buf));
	roundtrip(buf, sizeof(buf));
}

ZTEST(node_proto_cobs, test_roundtrip_zeros_at_edges)
{
	const uint8_t buf[] = {0x00, 0x11, 0x00, 0x00, 0x22, 0x00};

	roundtrip(buf, sizeof(buf));
}

ZTEST(node_proto_cobs, test_roundtrip_254_run)
{
	uint8_t buf[300];

	for (size_t i = 0; i < sizeof(buf); i++) {
		buf[i] = (uint8_t)(i % 254 + 1); /* never zero -> long runs */
	}
	roundtrip(buf, sizeof(buf));
}

ZTEST(node_proto_cobs, test_roundtrip_exact_254_nonzero)
{
	uint8_t buf[254];

	memset(buf, 0xAB, sizeof(buf)); /* forces a 0xFF code boundary */
	roundtrip(buf, sizeof(buf));
}

ZTEST(node_proto_cobs, test_encode_enospc)
{
	const uint8_t buf[] = {0x11, 0x22, 0x33};
	uint8_t out[2]; /* needs 4 */

	zassert_equal(remappr_cobs_encode(buf, sizeof(buf), out, sizeof(out)),
		      REMAPPR_NP_ENOSPC);
}

ZTEST(node_proto_cobs, test_decode_embedded_delimiter_rejected)
{
	const uint8_t bad[] = {0x03, 0x11, 0x00, 0x22}; /* zero mid-frame */
	uint8_t out[16];

	zassert_equal(remappr_cobs_decode(bad, sizeof(bad), out, sizeof(out)),
		      REMAPPR_NP_EBADFRAME);
}

ZTEST(node_proto_cobs, test_decode_run_overruns_input)
{
	const uint8_t bad[] = {0x09, 0x11}; /* code says 8 bytes, only 1 present */
	uint8_t out[16];

	zassert_equal(remappr_cobs_decode(bad, sizeof(bad), out, sizeof(out)),
		      REMAPPR_NP_EBADFRAME);
}

ZTEST(node_proto_cobs, test_decode_empty_rejected)
{
	uint8_t src[1] = {0};
	uint8_t out[4] = {0};

	zassert_equal(remappr_cobs_decode(src, 0, out, sizeof(out)),
		      REMAPPR_NP_EBADFRAME);
}

ZTEST_SUITE(node_proto_cobs, NULL, NULL, NULL, NULL, NULL);
