/*
 * Container codec suite: header parsing, framing bounds, CRC, version gating,
 * and table iteration (§19). Every malformed input must fail cleanly, never
 * read out of bounds.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A_USAGE 0x04

static const uint16_t two_idx[2] = {0, 0};

/* A minimal well-formed blob: 1 layer × 2 positions, 1 KEY behavior. */
static void build_min(struct bb *b)
{
	bb_init(b);
	bb_layer(b, 1, 2, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A_USAGE, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, two_idx, 2);
	bb_finalize(b, 2, 1, 41);
}

ZTEST(blob_container, test_valid_blob)
{
	struct bb b;
	struct remappr_blob_header h;

	build_min(&b);
	zassert_equal(remappr_blob_validate(b.buf, b.len, &h), REMAPPR_CONFIG_OK);
	zassert_equal(h.magic, REMAPPR_BLOB_MAGIC);
	zassert_equal(h.schema_version, 2);
	zassert_equal(h.config_version, 41);
}

ZTEST(blob_container, test_too_short)
{
	uint8_t tiny[8] = {0};

	zassert_equal(remappr_blob_validate(tiny, sizeof(tiny), NULL),
		      REMAPPR_CONFIG_ERR_TRUNCATED);
	zassert_equal(remappr_blob_validate(NULL, 0, NULL),
		      REMAPPR_CONFIG_ERR_TRUNCATED);
}

ZTEST(blob_container, test_bad_magic)
{
	struct bb b;

	build_min(&b);
	b.buf[0] ^= 0xFF; /* corrupt magic */
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_ERR_MAGIC);
}

ZTEST(blob_container, test_reader_version_too_new)
{
	struct bb b;

	build_min(&b);
	b.buf[6] = 0xFF; /* min_reader_version high byte/value */
	b.buf[7] = 0x00;
	/* recompute CRC stays valid (header is not CRC'd), magic intact */
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_ERR_READER_VER);
}

ZTEST(blob_container, test_crc_mismatch)
{
	struct bb b;

	build_min(&b);
	b.buf[REMAPPR_BLOB_HEADER_LEN] ^= 0xFF; /* flip a body byte */
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_ERR_CRC);
}

ZTEST(blob_container, test_body_len_overruns_buffer)
{
	struct bb b;

	build_min(&b);
	bb_patch32(&b, 12, 0xFFFFU); /* body_len far exceeds buffer */
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_ERR_TRUNCATED);
}

ZTEST(blob_container, test_table_frame_overrun)
{
	struct bb b;

	bb_init(&b);
	/* One table whose declared length runs past the body. */
	bb_put16(&b, REMAPPR_TBL_LAYER);
	bb_put16(&b, 1);
	bb_put32(&b, 9999); /* bogus length */
	bb_put16(&b, 1);
	bb_put16(&b, 2);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(blob_container, test_iteration_and_find)
{
	struct bb b;
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	build_min(&b);
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_OK);

	/* Iterate: expect LAYER, BEHAVIOR, BINDING in order. */
	struct remappr_blob_iter it;
	uint16_t id;
	int n = 0;
	uint16_t ids[8];

	remappr_blob_iter_init(&it, b.buf, b.len);
	while (remappr_blob_iter_next(&it, &id, &ver, &data, &dlen)) {
		ids[n++] = id;
	}
	zassert_equal(n, 3, "three tables");
	zassert_equal(ids[0], REMAPPR_TBL_LAYER);
	zassert_equal(ids[1], REMAPPR_TBL_BEHAVIOR);
	zassert_equal(ids[2], REMAPPR_TBL_BINDING);

	zassert_true(remappr_blob_find_table(b.buf, b.len, REMAPPR_TBL_BINDING,
					     &ver, &data, &dlen));
	zassert_equal(dlen, 4, "2 cells * u16");
	zassert_false(remappr_blob_find_table(b.buf, b.len, REMAPPR_TBL_MOUSE,
					      &ver, &data, &dlen));
}

ZTEST(blob_container, test_unknown_table_is_skipped)
{
	struct bb b;
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	bb_init(&b);
	bb_layer(&b, 1, 2, 200, 0);
	/* An unknown table id the reader has never heard of. */
	bb_table_begin(&b, 0x7FFF, 3);
	bb_put32(&b, 0xDEADBEEF);
	bb_table_end(&b);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, two_idx, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL),
		      REMAPPR_CONFIG_OK);
	/* Known tables still locate past the unknown one. */
	zassert_true(remappr_blob_find_table(b.buf, b.len, REMAPPR_TBL_BINDING,
					     &ver, &data, &dlen));
}

ZTEST_SUITE(blob_container, NULL, NULL, NULL, NULL, NULL);
