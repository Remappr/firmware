/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/*
 * Unit tests for the LOCAL radio-link bond blob codec (bond_codec.h): the
 * v1<->v2 on-NVS serialization that persists a node's own RUCP §6 short-id.
 * Corrupting this codec bricks a paired node across reboot, so the byte layout,
 * little-endian tail, and v1->v2 backfill/upgrade paths are pinned here.
 */
#include <zephyr/ztest.h>
#include <string.h>

#include "bond_codec.h"

static struct remappr_link_bond sample_bond(void)
{
	struct remappr_link_bond b = {
		.version = 0x0102,
		.device_type = 3,
		.link = {
			.pipe = 5,
			.addr_base = {0xDE, 0xAD, 0xBE, 0xEF},
			.addr_prefix = 0x77,
		},
		.short_id = 5,
	};

	for (int i = 0; i < REMAPPR_RADIO_LTK_LEN; i++) {
		b.ltk[i] = (uint8_t)(0xA0 + i);
	}
	return b;
}

static void assert_bond_eq(const struct remappr_link_bond *a,
			   const struct remappr_link_bond *b)
{
	zassert_equal(a->version, b->version);
	zassert_equal(a->device_type, b->device_type);
	zassert_equal(a->link.pipe, b->link.pipe);
	zassert_mem_equal(a->link.addr_base, b->link.addr_base,
			  REMAPPR_PAIR_ADDR_LEN);
	zassert_equal(a->link.addr_prefix, b->link.addr_prefix);
	zassert_mem_equal(a->ltk, b->ltk, REMAPPR_RADIO_LTK_LEN);
	zassert_equal(a->short_id, b->short_id);
}

ZTEST_SUITE(bond_codec, NULL, NULL, NULL, NULL, NULL);

/* v2 layout is exactly v1 plus the 2-byte short_id tail. */
ZTEST(bond_codec, test_blob_lengths)
{
	zassert_equal(BOND_BLOB_LEN, BOND_BLOB_LEN_V1 + 2U);
}

/* Full v2 round-trip preserves every field, short_id included. */
ZTEST(bond_codec, test_v2_roundtrip)
{
	struct remappr_link_bond in = sample_bond();
	uint8_t blob[BOND_BLOB_LEN];
	struct remappr_link_bond out;

	bond_encode(&in, blob);
	bond_decode(blob, BOND_BLOB_LEN, &out);
	assert_bond_eq(&out, &in);
}

/* short_id is serialized little-endian into the v2 tail. */
ZTEST(bond_codec, test_short_id_le_tail)
{
	struct remappr_link_bond in = sample_bond();
	uint8_t blob[BOND_BLOB_LEN];

	in.short_id = 0xBEEF;
	bond_encode(&in, blob);
	zassert_equal(blob[BOND_BLOB_LEN_V1], 0xEF);
	zassert_equal(blob[BOND_BLOB_LEN_V1 + 1U], 0xBE);
}

/* A v1-length blob has no short_id: decode must ignore any tail bytes and
 * recover short_id from the persisted pipe (the direct-bond invariant). */
ZTEST(bond_codec, test_v1_backfill_from_pipe)
{
	struct remappr_link_bond in = sample_bond();
	uint8_t blob[BOND_BLOB_LEN];
	struct remappr_link_bond out;

	in.short_id = 0xABCD; /* present in the v2 tail bytes... */
	bond_encode(&in, blob);
	/* ...but a v1-length decode must not read them. */
	bond_decode(blob, BOND_BLOB_LEN_V1, &out);
	zassert_equal(out.short_id, in.link.pipe,
		      "v1 decode must backfill short_id from pipe");
	zassert_not_equal(out.short_id, 0xABCD);
}

/* v1 load -> backfill -> re-store -> v2 reload: short_id (== pipe) survives the
 * one-time on-store upgrade, and all other fields are intact. */
ZTEST(bond_codec, test_v1_to_v2_upgrade)
{
	struct remappr_link_bond in = sample_bond();
	uint8_t v1[BOND_BLOB_LEN];
	uint8_t v2[BOND_BLOB_LEN];
	struct remappr_link_bond mid, out;

	in.short_id = 9; /* deliberately != pipe (5) */
	bond_encode(&in, v1);

	bond_decode(v1, BOND_BLOB_LEN_V1, &mid); /* loaded as v1 -> backfill */
	zassert_equal(mid.short_id, in.link.pipe);

	bond_encode(&mid, v2);              /* next store writes full v2 */
	bond_decode(v2, BOND_BLOB_LEN, &out); /* reload as v2 */
	zassert_equal(out.short_id, in.link.pipe);
	assert_bond_eq(&out, &mid);
}

/* A blob whose pipe is not a bonded pipe (1..7) is corrupt and must be
 * reported unusable instead of restored. */
ZTEST(bond_codec, test_out_of_range_pipe_rejected)
{
	struct remappr_link_bond in = sample_bond();
	uint8_t blob[BOND_BLOB_LEN];
	struct remappr_link_bond out;
	static const uint8_t bad_pipes[] = {0U, 8U, 31U, 0xFFU};

	bond_encode(&in, blob);
	zassert_true(bond_decode(blob, BOND_BLOB_LEN, &out), "pipe 5 is valid");

	for (size_t i = 0; i < ARRAY_SIZE(bad_pipes); i++) {
		blob[3] = bad_pipes[i];
		zassert_false(bond_decode(blob, BOND_BLOB_LEN, &out),
			      "pipe %u must be rejected", bad_pipes[i]);
		zassert_false(bond_decode(blob, BOND_BLOB_LEN_V1, &out),
			      "v1 pipe %u must be rejected", bad_pipes[i]);
	}
}
