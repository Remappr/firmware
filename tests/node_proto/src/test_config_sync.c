/*
 * Config replication (§19) tests: the pull decision, CONFIG_SYNC REQ/CHUNK
 * serde with golden vectors, and the in-order reassembly receiver (multi-chunk
 * transfer, duplicate + gap handling, version restart, capacity guard).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/config_sync.h>

/* ---- pull decision ------------------------------------------------------- */

ZTEST(config_sync, test_compare_verdict)
{
	/* same version + crc -> current. */
	zassert_equal(remappr_cfgsync_compare(5, 0xAAAA, 5, 0xAAAA),
		      REMAPPR_CFGSYNC_CURRENT);
	/* remote newer -> stale (pull). */
	zassert_equal(remappr_cfgsync_compare(5, 0xAAAA, 6, 0x1234),
		      REMAPPR_CFGSYNC_STALE);
	/* we are newer -> current (no pull). */
	zassert_equal(remappr_cfgsync_compare(7, 0xAAAA, 6, 0x1234),
		      REMAPPR_CFGSYNC_CURRENT);
	/* same version, different crc -> diverged (upstream wins). */
	zassert_equal(remappr_cfgsync_compare(5, 0xAAAA, 5, 0xBBBB),
		      REMAPPR_CFGSYNC_DIVERGED);
}

/* ---- serde + golden ------------------------------------------------------ */

ZTEST(config_sync, test_req_serde_golden)
{
	struct remappr_cfgsync_req r = {
		.version = 0x01020304, .offset = 0x05060708, .max_len = 0x0090,
	};
	const uint8_t golden[] = {
		0x04, 0x03, 0x02, 0x01, 0x08, 0x07, 0x06, 0x05, 0x90, 0x00,
	};
	uint8_t buf[16];
	int n = remappr_cfgsync_req_encode(&r, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_CFGSYNC_REQ_WIRE);
	zassert_mem_equal(buf, golden, sizeof(golden), "req bytes");

	struct remappr_cfgsync_req back;
	zassert_equal(remappr_cfgsync_req_decode(buf, (size_t)n, &back),
		      REMAPPR_NP_OK);
	zassert_equal(back.version, r.version);
	zassert_equal(back.offset, r.offset);
	zassert_equal(back.max_len, r.max_len);
	zassert_equal(remappr_cfgsync_req_decode(buf, 9, &back),
		      REMAPPR_NP_ETOOSHORT);
}

ZTEST(config_sync, test_chunk_serde_roundtrip)
{
	const uint8_t data[] = {0xDE, 0xAD, 0xBE, 0xEF, 0x42};
	struct remappr_cfgsync_chunk c = {
		.version = 9, .offset = 16, .total_len = 100,
		.blob_crc = 0xCAFEBABE, .len = sizeof(data), .data = data,
	};
	uint8_t buf[64];
	int n = remappr_cfgsync_chunk_encode(&c, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_CFGSYNC_CHUNK_WIRE_MIN + (int)sizeof(data));

	struct remappr_cfgsync_chunk back;
	zassert_equal(remappr_cfgsync_chunk_decode(buf, (size_t)n, &back),
		      REMAPPR_NP_OK);
	zassert_equal(back.version, c.version);
	zassert_equal(back.offset, c.offset);
	zassert_equal(back.total_len, c.total_len);
	zassert_equal(back.blob_crc, c.blob_crc);
	zassert_equal(back.len, c.len);
	zassert_mem_equal(back.data, data, sizeof(data), "chunk data");

	/* a chunk that overruns the declared blob is rejected. */
	struct remappr_cfgsync_chunk bad = c;
	bad.offset = 98; /* 98 + 5 > 100 */
	zassert_equal(remappr_cfgsync_chunk_encode(&bad, buf, sizeof(buf)),
		      REMAPPR_NP_EINVAL);
}

/* ---- receiver reassembly ------------------------------------------------- */

static struct remappr_cfgsync_chunk mk_chunk(uint32_t ver, uint32_t off,
					     uint32_t total, uint32_t crc,
					     const uint8_t *d, uint16_t len)
{
	struct remappr_cfgsync_chunk c = {
		.version = ver, .offset = off, .total_len = total,
		.blob_crc = crc, .len = len, .data = d,
	};
	return c;
}

ZTEST(config_sync, test_rx_multichunk_in_order)
{
	const uint8_t blob[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
	uint8_t out[10];
	struct remappr_cfgsync_rx rx;

	remappr_cfgsync_rx_init(&rx, out, sizeof(out));

	struct remappr_cfgsync_chunk c0 =
		mk_chunk(3, 0, 10, 0xABCD, &blob[0], 4);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &c0), REMAPPR_CFGSYNC_RX_OK);
	zassert_equal(remappr_cfgsync_rx_received(&rx), 4);
	zassert_false(remappr_cfgsync_rx_complete(&rx));

	struct remappr_cfgsync_chunk c1 =
		mk_chunk(3, 4, 10, 0xABCD, &blob[4], 4);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &c1), REMAPPR_CFGSYNC_RX_OK);

	struct remappr_cfgsync_chunk c2 =
		mk_chunk(3, 8, 10, 0xABCD, &blob[8], 2);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &c2), REMAPPR_CFGSYNC_RX_DONE);
	zassert_true(remappr_cfgsync_rx_complete(&rx));
	zassert_equal(remappr_cfgsync_rx_received(&rx), 10);
	zassert_mem_equal(out, blob, sizeof(blob), "assembled blob");
}

ZTEST(config_sync, test_rx_duplicate_and_gap)
{
	const uint8_t blob[8] = {10, 11, 12, 13, 14, 15, 16, 17};
	uint8_t out[8];
	struct remappr_cfgsync_rx rx;

	remappr_cfgsync_rx_init(&rx, out, sizeof(out));

	struct remappr_cfgsync_chunk c0 = mk_chunk(1, 0, 8, 0x55, &blob[0], 4);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &c0), REMAPPR_CFGSYNC_RX_OK);

	/* Re-feeding the first chunk is an idempotent duplicate. */
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &c0), REMAPPR_CFGSYNC_RX_DUP);
	zassert_equal(remappr_cfgsync_rx_received(&rx), 4);

	/* A forward gap (offset past received) asks for a re-request. */
	struct remappr_cfgsync_chunk gap = mk_chunk(1, 6, 8, 0x55, &blob[6], 2);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &gap), REMAPPR_CFGSYNC_RX_GAP);
	zassert_equal(remappr_cfgsync_rx_received(&rx), 4, "gap stores nothing");

	/* The in-order continuation then completes it. */
	struct remappr_cfgsync_chunk c1 = mk_chunk(1, 4, 8, 0x55, &blob[4], 4);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &c1), REMAPPR_CFGSYNC_RX_DONE);
	zassert_mem_equal(out, blob, sizeof(blob), "assembled blob");
}

ZTEST(config_sync, test_rx_version_restart_and_capacity)
{
	const uint8_t blob[6] = {1, 2, 3, 4, 5, 6};
	uint8_t out[6];
	struct remappr_cfgsync_rx rx;

	remappr_cfgsync_rx_init(&rx, out, sizeof(out));

	/* Partial transfer of version 1. */
	struct remappr_cfgsync_chunk v1 = mk_chunk(1, 0, 6, 0xAA, &blob[0], 3);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &v1), REMAPPR_CFGSYNC_RX_OK);
	zassert_equal(remappr_cfgsync_rx_received(&rx), 3);

	/* A newer version restarts the transfer from zero. */
	struct remappr_cfgsync_chunk v2 = mk_chunk(2, 0, 6, 0xBB, &blob[0], 6);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &v2), REMAPPR_CFGSYNC_RX_DONE);
	zassert_equal(rx.version, 2);

	/* A blob larger than the buffer is refused. */
	remappr_cfgsync_rx_init(&rx, out, sizeof(out));
	struct remappr_cfgsync_chunk big = mk_chunk(3, 0, 99, 0xCC, &blob[0], 3);
	zassert_equal(remappr_cfgsync_rx_feed(&rx, &big),
		      REMAPPR_CFGSYNC_RX_ENOSPC);
}

ZTEST_SUITE(config_sync, NULL, NULL, NULL, NULL, NULL);
