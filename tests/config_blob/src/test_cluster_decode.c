/*
 * CLUSTER decode suite (§5.2 mode-A): TBL_CLUSTER expands into a
 * remappr_cluster_config (per-node UID -> absolute position/encoder/pointer
 * base), UID lookup resolves a known node and drops an unknown one, an absent
 * table declares no cluster, and the §21 final gate rejects a pool overflow or a
 * truncated frame.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>
#include <string.h>
#include <zephyr/sys/byteorder.h>

ZTEST_SUITE(cluster_decode, NULL, NULL, NULL, NULL, NULL);

static struct remappr_cluster_node node_pool[8];

static const uint8_t uid_a[4] = {0xDE, 0xAD, 0xBE, 0xEF};
static const uint8_t uid_b[6] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

ZTEST(cluster_decode, test_decode_two_nodes_and_find)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	const struct bb_cluster_node nodes[2] = {
		{uid_a, 4, 0,  6, 5, 0, 0},
		{uid_b, 6, 30, 4, 4, 2, 1},
	};

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.node_count, 2);
	zassert_not_null(cfg.nodes);
	zassert_equal(cfg.nodes[0].uid_len, 4);
	zassert_equal(cfg.nodes[0].position_base, 0);
	zassert_equal(cfg.nodes[1].position_base, 30);
	zassert_equal(cfg.nodes[1].rows, 4);
	zassert_equal(cfg.nodes[1].cols, 4);
	zassert_equal(cfg.nodes[1].encoder_base, 2);
	zassert_equal(cfg.nodes[1].pointer_base, 1);

	/* UID lookup resolves the right entry. */
	const struct remappr_cluster_node *n = remappr_cluster_find(&cfg, uid_b, 6);

	zassert_not_null(n);
	zassert_equal(n->position_base, 30);
	zassert_equal(remappr_cluster_find(&cfg, uid_a, 4)->position_base, 0);

	/* An unknown UID drops (mode-A events from it are discarded, §5.2). */
	const uint8_t nope[4] = {0x00, 0x00, 0x00, 0x01};

	zassert_is_null(remappr_cluster_find(&cfg, nope, 4),
			"absent UID must not resolve");
	/* A matching prefix of the wrong length must not match. */
	zassert_is_null(remappr_cluster_find(&cfg, uid_a, 3),
			"prefix of wrong length must not match");
}

ZTEST(cluster_decode, test_absent_table_ok)
{
	struct bb b;
	struct remappr_cluster_config cfg;

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0); /* a blob with a LAYER table but no CLUSTER */
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.node_count, 0, "absent table declares no cluster");
	zassert_is_null(cfg.nodes);

	const uint8_t any[1] = {0x01};

	zassert_is_null(remappr_cluster_find(&cfg, any, 1));
}

ZTEST(cluster_decode, test_pool_too_small_rejected)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	struct remappr_cluster_node tiny[1];
	const struct bb_cluster_node nodes[2] = {
		{uid_a, 4, 0, 1, 1, 0, 0},
		{uid_b, 6, 5, 1, 1, 0, 0},
	};

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, tiny,
						    ARRAY_SIZE(tiny), &cfg),
		      REMAPPR_CONFIG_ERR_BOUNDS, "count exceeds caller pool");
}

ZTEST(cluster_decode, test_truncated_frame_rejected)
{
	struct bb b;
	struct remappr_cluster_config cfg;

	/* Claim 3 nodes but write only the header — count*stride overruns. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_CLUSTER, 1);
	bb_put8(&b, 3); /* node_count */
	bb_put8(&b, 0); /* flags */
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME, "count overruns the frame");
}

ZTEST(cluster_decode, test_bad_version_rejected)
{
	struct bb b;
	struct remappr_cluster_config cfg;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_CLUSTER, 3); /* unsupported version */
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* §5.2 resolve step: a source UID + node-relative key position -> absolute
 * cluster position. Node A owns positions [0,30) at base 0; node B owns [0,16)
 * at base 30. In range -> OK with position_base added; a position past rows*cols
 * or an unknown UID is a drop the coordinator counts, not an error. */
ZTEST(cluster_decode, test_resolve_position)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	uint16_t abs = 0xFFFF;
	const struct bb_cluster_node nodes[2] = {
		{uid_a, 4, 0,  6, 5, 0, 0}, /* 6*5 = 30 positions, base 0 */
		{uid_b, 6, 30, 4, 4, 0, 0}, /* 4*4 = 16 positions, base 30 */
	};

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 2);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);

	/* Node A: local 0 and the last valid position map through base 0. */
	zassert_equal(remappr_cluster_resolve(&cfg, uid_a, 4, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 0);
	zassert_equal(remappr_cluster_resolve(&cfg, uid_a, 4, 29, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 29);

	/* Node B: local 0 lands at its base; the last valid at base + 15. */
	zassert_equal(remappr_cluster_resolve(&cfg, uid_b, 6, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 30);
	zassert_equal(remappr_cluster_resolve(&cfg, uid_b, 6, 15, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 45);

	/* One past rows*cols is a drop (OOB), and abs is left untouched. */
	abs = 0x1234;
	zassert_equal(remappr_cluster_resolve(&cfg, uid_a, 4, 30, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB, "pos == span drops");
	zassert_equal(abs, 0x1234, "abs must not be written on a drop");
	zassert_equal(remappr_cluster_resolve(&cfg, uid_b, 6, 16, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB);

	/* An unknown source UID drops (mode-A events from it are discarded). */
	const uint8_t nope[4] = {0x00, 0x00, 0x00, 0x01};

	zassert_equal(remappr_cluster_resolve(&cfg, nope, 4, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_NO_NODE);
	/* An absent cluster (no table) resolves nothing. */
	struct remappr_cluster_config empty = {0};

	zassert_equal(remappr_cluster_resolve(&empty, uid_a, 4, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_NO_NODE);
}

/* A node whose base sits at the top of the u16 position space: a valid local
 * position still overflows the absolute position. The widened add catches it as
 * a drop rather than wrapping to a bogus low position (the §21 final gate). */
ZTEST(cluster_decode, test_resolve_overflow_guard)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	uint16_t abs = 0;
	const struct bb_cluster_node nodes[1] = {
		{uid_a, 4, 0xFFFF, 1, 4, 0, 0}, /* base 65535, 4 positions */
	};

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 1);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);

	/* Local 0 still fits (== base); local 1 would be 65536 -> OOB. */
	zassert_equal(remappr_cluster_resolve(&cfg, uid_a, 4, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 0xFFFF);
	zassert_equal(remappr_cluster_resolve(&cfg, uid_a, 4, 1, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB, "base+pos past u16 must drop");
}

/* resolve_node is the fast-path primitive the RX merge caches per source: it
 * takes an already-found node (no UID search) and runs the identical bound/base
 * math. It must match remappr_cluster_resolve node-for-node (find + this), and a
 * NULL node (a cache miss) must drop as NO_NODE just like an absent UID. */
ZTEST(cluster_decode, test_resolve_node)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	uint16_t abs = 0xFFFF;
	const struct bb_cluster_node nodes[2] = {
		{uid_a, 4, 0,  6, 5, 0, 0}, /* [0, 30)  */
		{uid_b, 6, 30, 4, 4, 0, 0}, /* [30, 46) */
	};

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 2);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);

	const struct remappr_cluster_node *na = remappr_cluster_find(&cfg, uid_a, 4);
	const struct remappr_cluster_node *nb = remappr_cluster_find(&cfg, uid_b, 6);

	zassert_not_null(na);
	zassert_not_null(nb);

	/* Direct node resolve: first, last-valid, and one-past (OOB, abs kept). */
	zassert_equal(remappr_cluster_resolve_node(na, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 0);
	zassert_equal(remappr_cluster_resolve_node(na, 29, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 29);
	zassert_equal(remappr_cluster_resolve_node(nb, 15, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 45);

	abs = 0x1234;
	zassert_equal(remappr_cluster_resolve_node(na, 30, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB, "pos == span drops");
	zassert_equal(abs, 0x1234, "abs must not be written on a drop");

	/* A NULL node (cache miss) drops as NO_NODE — same as an absent UID. */
	zassert_equal(remappr_cluster_resolve_node(NULL, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_NO_NODE);

	/* Equivalence sweep: for every source and a range spanning valid + OOB, the
	 * cached (find + resolve_node) path must equal the one-shot resolve, status
	 * and abs alike — the refactor is behavior-preserving. */
	for (uint16_t pos = 0; pos < 40; pos++) {
		uint16_t abs_direct = 0xAAAA, abs_oneshot = 0x5555;
		enum remappr_cluster_resolve_status s_direct =
			remappr_cluster_resolve_node(na, pos, &abs_direct);
		enum remappr_cluster_resolve_status s_oneshot =
			remappr_cluster_resolve(&cfg, uid_a, 4, pos, &abs_oneshot);

		zassert_equal(s_direct, s_oneshot, "status mismatch at pos %u", pos);
		if (s_direct == REMAPPR_CLUSTER_RESOLVE_OK) {
			zassert_equal(abs_direct, abs_oneshot,
				      "abs mismatch at pos %u", pos);
		}
	}
}

/* §21 final gate for the map itself: every node's [base, base+rows*cols) must fit
 * the coordinator's keymap (num_positions), and ranges must be disjoint. */
ZTEST(cluster_decode, test_validate_fit)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	uint8_t bad = 0xFF;
	const struct bb_cluster_node ok[2] = {
		{uid_a, 4, 0,  6, 5, 0, 0}, /* [0, 30)  */
		{uid_b, 6, 30, 4, 4, 0, 0}, /* [30, 46) */
	};

	bb_init(&b);
	bb_cluster(&b, 0, ok, 2);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);

	/* Disjoint and inside a 46-cell keymap. */
	zassert_equal(remappr_cluster_validate(&cfg, 46, &bad),
		      REMAPPR_CLUSTER_VALIDATE_OK);
	/* One cell short: the last node runs past the keymap, and is named. */
	zassert_equal(remappr_cluster_validate(&cfg, 45, &bad),
		      REMAPPR_CLUSTER_VALIDATE_OOB);
	zassert_equal(bad, 1);
	/* NULL bad_node_out is allowed. */
	zassert_equal(remappr_cluster_validate(&cfg, 45, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OOB);
	/* An absent cluster validates trivially. */
	struct remappr_cluster_config empty = {0};

	zassert_equal(remappr_cluster_validate(&empty, 0, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK);
}

ZTEST(cluster_decode, test_validate_overlap_and_empty)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	uint8_t bad = 0xFF;
	const uint8_t uid_c[4] = {0x0C, 0x1C, 0x2C, 0x3C};
	/* B [20,24) lands inside A [0,30); C is a zero-key node whose base sits in
	 * A's range on paper but occupies nothing, so it must not trip overlap. */
	const struct bb_cluster_node nodes[3] = {
		{uid_a, 4, 0,  6, 5, 0, 0}, /* [0, 30)          */
		{uid_b, 6, 20, 2, 2, 0, 0}, /* [20, 24) — overlaps A */
		{uid_c, 4, 5,  0, 4, 0, 0}, /* span 0 — benign  */
	};

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 3);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);

	zassert_equal(remappr_cluster_validate(&cfg, 100, &bad),
		      REMAPPR_CLUSTER_VALIDATE_OVERLAP);
	zassert_equal(bad, 1, "the later overlapping node is reported");

	/* Drop the overlapping node: A + the empty C validate clean, even with the
	 * empty node's base inside A's range and a keymap sized to A alone. */
	const struct bb_cluster_node clean[2] = {
		{uid_a, 4, 0, 6, 5, 0, 0},
		{uid_c, 4, 5, 0, 4, 0, 0},
	};
	struct bb b2;

	bb_init(&b2);
	bb_cluster(&b2, 0, clean, 2);
	bb_finalize(&b2, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b2.buf, b2.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(remappr_cluster_validate(&cfg, 30, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK,
		      "an empty node neither overruns nor overlaps");
}

/* ---- TBL_CLUSTER_SEC (§6 election/roster PSK, N5b-2) ------------------- */

ZTEST(cluster_decode, test_psk_present)
{
	struct bb b;
	uint8_t out[REMAPPR_CLUSTER_PSK_LEN];
	bool present = false;
	const uint8_t psk[REMAPPR_CLUSTER_PSK_LEN] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};

	bb_init(&b);
	bb_cluster_psk(&b, psk);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster_psk(b.buf, b.len, out,
							&present),
		      REMAPPR_CONFIG_OK);
	zassert_true(present, "a PSK table sets present");
	zassert_mem_equal(out, psk, sizeof(psk), "key copied verbatim");
}

/* The PSK never leaves the device on the read-back path. READ_CONFIG_CHUNK is
 * unsealed, so anything left in the returned bytes is readable by any host.
 *
 * Note the returned image no longer matches the blob's CRC — scrubbing body
 * bytes necessarily breaks it, exactly as the §17 private-macro scrub does. A
 * read-back is for inspection, not for pushing straight back. */
ZTEST(cluster_decode, test_redacts_psk_on_read_back)
{
	struct bb b;
	uint8_t orig[BB_CAP];
	const uint8_t psk[REMAPPR_CLUSTER_PSK_LEN] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
	uint32_t key_at = 0;
	bool located = false;

	bb_init(&b);
	bb_cluster_psk(&b, psk);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL), REMAPPR_CONFIG_OK);
	memcpy(orig, b.buf, b.len);

	for (uint32_t i = 0; i + REMAPPR_CLUSTER_PSK_LEN <= b.len; i++) {
		if (memcmp(&orig[i], psk, REMAPPR_CLUSTER_PSK_LEN) == 0) {
			key_at = i;
			located = true;
			break;
		}
	}
	zassert_true(located, "test blob must actually carry the key");

	/* Redact the whole blob in place, as the control read path does per chunk. */
	remappr_config_redact_cluster_psk(b.buf, b.len, 0, b.buf, b.len);

	for (uint32_t i = 0; i + REMAPPR_CLUSTER_PSK_LEN <= b.len; i++) {
		zassert_true(memcmp(&b.buf[i], psk, REMAPPR_CLUSTER_PSK_LEN) != 0,
			     "cluster PSK leaked at offset %u", i);
	}
	for (uint32_t i = key_at; i < key_at + REMAPPR_CLUSTER_PSK_LEN; i++) {
		zassert_equal(b.buf[i], 0, "key byte %u not zeroed", i);
	}
	/* Everything else — blob header, table header — is untouched, so a host
	 * still sees that the cluster is authenticated. */
	for (uint32_t i = 0; i < b.len; i++) {
		if (i >= key_at && i < key_at + REMAPPR_CLUSTER_PSK_LEN) {
			continue;
		}
		zassert_equal(b.buf[i], orig[i], "non-key byte %u changed", i);
	}
}

/* Regression: a blob may carry TBL_CLUSTER_SEC twice (the validator admits
 * duplicate ids; the decoder uses the first). The second, shadow key was left in
 * the clear because only the first table was scrubbed. */
ZTEST(cluster_decode, test_redacts_every_duplicate_psk_table)
{
	struct bb b;
	const uint8_t psk1[REMAPPR_CLUSTER_PSK_LEN] = {
		0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
		0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};
	const uint8_t psk2[REMAPPR_CLUSTER_PSK_LEN] = {
		0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
		0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF};

	bb_init(&b);
	bb_cluster_psk(&b, psk1);
	bb_cluster_psk(&b, psk2);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL), REMAPPR_CONFIG_OK,
		      "duplicates stay structurally valid");

	remappr_config_redact_cluster_psk(b.buf, b.len, 0, b.buf, b.len);

	for (uint32_t i = 0; i + 4U <= b.len; i++) {
		zassert_true(memcmp(&b.buf[i], psk1, 4U) != 0, "first key leaked");
		zassert_true(memcmp(&b.buf[i], psk2, 4U) != 0, "shadow key leaked");
	}
}

/* A chunked read must scrub the part of the key inside ITS window — the host
 * reads the blob back in frames, so the key routinely straddles a boundary. */
ZTEST(cluster_decode, test_redacts_psk_across_chunk_boundary)
{
	struct bb b;
	uint8_t win[16];
	const uint8_t psk[REMAPPR_CLUSTER_PSK_LEN] = {
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};

	bb_init(&b);
	bb_cluster_psk(&b, psk);
	bb_finalize(&b, 2, 1, 1);

	for (uint32_t off = 0; off + sizeof(win) <= b.len; off += 4U) {
		memcpy(win, &b.buf[off], sizeof(win));
		remappr_config_redact_cluster_psk(b.buf, b.len, off, win, sizeof(win));
		for (uint32_t i = 0; i + 4U <= sizeof(win); i++) {
			zassert_true(memcmp(&win[i], psk, 4U) != 0,
				     "key bytes leaked in the window at %u", off);
		}
	}
}

ZTEST(cluster_decode, test_psk_absent)
{
	struct bb b;
	uint8_t out[REMAPPR_CLUSTER_PSK_LEN];
	uint8_t zero[REMAPPR_CLUSTER_PSK_LEN] = {0};
	bool present = true;
	const struct bb_cluster_node nodes[1] = {{uid_a, 4, 0, 6, 5, 0, 0}};

	/* A blob with a CLUSTER map but no CLUSTER_SEC -> unauthenticated. */
	bb_init(&b);
	bb_cluster(&b, 0, nodes, 1);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster_psk(b.buf, b.len, out,
							&present),
		      REMAPPR_CONFIG_OK);
	zassert_false(present, "absent table -> not present");
	zassert_mem_equal(out, zero, sizeof(zero), "absent -> zeroed out");
}

ZTEST(cluster_decode, test_psk_truncated_rejected)
{
	struct bb b;
	uint8_t out[REMAPPR_CLUSTER_PSK_LEN];
	bool present = true;

	/* A CLUSTER_SEC table shorter than the 16-byte key is a malformed frame. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_CLUSTER_SEC, 1);
	for (uint8_t i = 0; i < 8U; i++) {
		bb_put8(&b, 0xAB);
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster_psk(b.buf, b.len, out,
							&present),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_false(present);
}

ZTEST(cluster_decode, test_psk_bad_version_rejected)
{
	struct bb b;
	uint8_t out[REMAPPR_CLUSTER_PSK_LEN];
	bool present = true;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_CLUSTER_SEC, 2); /* unsupported version */
	for (uint8_t i = 0; i < REMAPPR_CLUSTER_PSK_LEN; i++) {
		bb_put8(&b, (uint8_t)(i + 1U));
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster_psk(b.buf, b.len, out,
							&present),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* ---- §N4c self-describing placement -------------------------------------- *
 * remappr_cluster_place assigns a node its own range from the geometry it
 * declared, so a coordinator can admit a follower no static table mentions. */

static const uint8_t uid_c[4] = {0xC0, 0xFF, 0xEE, 0x00};

/* An empty map (no static table) places from the floor up, and successive
 * followers stack without overlapping. */
ZTEST(cluster_decode, test_place_into_empty_map)
{
	struct remappr_cluster_config cfg = {
		.node_count = 0,
		.nodes = node_pool,
	};
	const struct remappr_cluster_node *n = NULL;

	/* floor 10 = the coordinator's own key space at the bottom of the keymap. */
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    4, 6, 200, 10, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(cfg.node_count, 1);
	zassert_equal(n->position_base, 10, "first placement starts at the floor");
	zassert_equal(n->rows, 4);
	zassert_equal(n->cols, 6);
	zassert_mem_equal(n->uid, uid_a, 4, "uid stored");

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_b, 6,
					    2, 3, 200, 10, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 34, "second stacks past the first (10+24)");

	/* Disjoint by construction — the map validates without a fix-up pass. */
	zassert_equal(remappr_cluster_validate(&cfg, 200, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK);
}

/* A placement fits itself AROUND static entries, whatever order they were
 * authored in: a small node takes the gap below them, a node too big for every
 * gap clears the highest range. Authored order must not matter. */
ZTEST(cluster_decode, test_place_around_static_entries)
{
	struct bb b;
	struct remappr_cluster_config cfg;
	const struct bb_cluster_node nodes[2] = {
		{uid_a, 4, 100, 2, 2, 0, 0}, /* authored high first */
		{uid_b, 6, 20,  4, 4, 0, 0},
	};
	const struct remappr_cluster_node *n = NULL;

	bb_init(&b);
	bb_cluster(&b, 0, nodes, 2);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, node_pool,
						    ARRAY_SIZE(node_pool), &cfg),
		      REMAPPR_CONFIG_OK);

	/* 5 cells fit the [0,20) gap below both static entries. */
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_c, 4,
					    1, 5, 200, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 0, "takes the gap below the static entries");

	/* 70 cells fit no gap — [5,20) is 15 and [36,100) is 64 — so they clear the
	 * top entry at 100+4, proving the scan considers the max end, not the last
	 * index (uid_a was authored first, yet sits highest). */
	uint8_t uid_d[3] = {0xAB, 0xCD, 0xEF};

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_d,
					    sizeof(uid_d), 7, 10, 200, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 104, "must clear the highest range (100+4)");
	zassert_equal(remappr_cluster_validate(&cfg, 200, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK);
}

/* A re-join keeps the range it already holds — placement never hands one node
 * two ranges, however many times it reconnects. */
ZTEST(cluster_decode, test_place_is_idempotent_per_uid)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *first = NULL, *again = NULL;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    3, 3, 100, 0, &first),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    3, 3, 100, 0, &again),
		      REMAPPR_CLUSTER_PLACE_PRESENT);
	zassert_equal(cfg.node_count, 1, "a re-join must not append");
	zassert_equal(again->position_base, first->position_base, "same range");
}

/* The §21 keymap-fit gate applies to a placement as it does to a static map:
 * a follower that would resolve past the keymap is refused, not truncated. */
ZTEST(cluster_decode, test_place_refuses_beyond_keymap)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *n = NULL;

	/* floor 10 + 5*5 = 35 > 30 positions. */
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    5, 5, 30, 10, &n),
		      REMAPPR_CLUSTER_PLACE_NO_SPACE);
	zassert_equal(cfg.node_count, 0, "a refused placement changes nothing");

	/* Exactly filling the keymap is allowed — the range is [base, base+span). */
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    4, 5, 30, 10, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 10);
	zassert_equal(remappr_cluster_validate(&cfg, 30, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK);
}

/* A full pool refuses rather than overruns the caller's array. */
ZTEST(cluster_decode, test_place_refuses_when_pool_full)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	uint8_t uid[2] = {0, 0};

	for (uint8_t i = 0; i < 4; i++) {
		uid[0] = (uint8_t)(i + 1U);
		zassert_equal(remappr_cluster_place(&cfg, 4, uid, sizeof(uid),
						    1, 1, 100, 0, NULL),
			      REMAPPR_CLUSTER_PLACE_OK, "fill %u", i);
	}
	uid[0] = 0xFF;
	zassert_equal(remappr_cluster_place(&cfg, 4, uid, sizeof(uid), 1, 1, 100, 0,
					    NULL),
		      REMAPPR_CLUSTER_PLACE_FULL);
	zassert_equal(cfg.node_count, 4);
}

/* Declarations that cannot address anything are rejected, never placed as a
 * zero-width range that would silently swallow position 0 of its neighbour. */
ZTEST(cluster_decode, test_place_rejects_bad_declarations)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    0, 6, 100, 0, NULL),
		      REMAPPR_CLUSTER_PLACE_EINVAL, "zero rows");
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 0,
					    4, 6, 100, 0, NULL),
		      REMAPPR_CLUSTER_PLACE_EINVAL, "empty uid");
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a,
					    REMAPPR_CLUSTER_UID_MAX + 1, 4, 6, 100, 0,
					    NULL),
		      REMAPPR_CLUSTER_PLACE_EINVAL, "oversized uid");
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), NULL, 4,
					    4, 6, 100, 0, NULL),
		      REMAPPR_CLUSTER_PLACE_EINVAL, "null uid");

	struct remappr_cluster_config no_pool = {.node_count = 0, .nodes = NULL};

	zassert_equal(remappr_cluster_place(&no_pool, 8, uid_a, 4, 4, 6, 100, 0, NULL),
		      REMAPPR_CLUSTER_PLACE_EINVAL, "no pool to append to");
	zassert_equal(cfg.node_count, 0);
}

/* A released range is RECLAIMED by the next node that fits it — the point of
 * first-fit. Without reuse a coordinator that outlives a few module swaps runs
 * out of address space even though most of it is idle. */
ZTEST(cluster_decode, test_unplace_frees_range_for_reuse)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *n = NULL;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 5, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 0);
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_b, 6,
					    2, 5, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 10);

	/* Unplug the FIRST one: its [0,10) range must come back. */
	zassert_true(remappr_cluster_unplace(&cfg, uid_a, 4));
	zassert_equal(cfg.node_count, 1, "released node is gone from the map");
	zassert_is_null(remappr_cluster_find(&cfg, uid_a, 4), "and unfindable");
	zassert_not_null(remappr_cluster_find(&cfg, uid_b, 6), "peer survives");
	zassert_equal(remappr_cluster_find(&cfg, uid_b, 6)->position_base, 10,
		      "a surviving node keeps its range");

	/* A same-size replacement lands in the hole rather than above everything. */
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_c, 4,
					    2, 5, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 0, "reclaims the freed range");
	zassert_equal(remappr_cluster_validate(&cfg, 100, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK);
}

/* A node too big for the hole skips past the live range instead of overlapping. */
ZTEST(cluster_decode, test_place_skips_hole_that_is_too_small)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *n = NULL;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    1, 4, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);            /* [0,4)   */
	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_b, 6,
					    1, 6, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);            /* [4,10)  */
	zassert_true(remappr_cluster_unplace(&cfg, uid_a, 4)); /* frees [0,4) */

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_c, 4,
					    1, 8, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(n->position_base, 10, "8 cells cannot fit the 4-cell hole");
	zassert_equal(remappr_cluster_validate(&cfg, 100, NULL),
		      REMAPPR_CLUSTER_VALIDATE_OK);
}

/* Releasing something that was never placed is a no-op, not a corruption. */
ZTEST(cluster_decode, test_unplace_unknown_is_noop)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	struct remappr_cluster_config no_pool = {.node_count = 0, .nodes = NULL};

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 2, 100, 0, NULL),
		      REMAPPR_CLUSTER_PLACE_OK);

	zassert_false(remappr_cluster_unplace(&cfg, uid_b, 6), "unknown uid");
	zassert_false(remappr_cluster_unplace(&cfg, uid_a, 3), "wrong uid length");
	zassert_false(remappr_cluster_unplace(&cfg, NULL, 4), "null uid");
	zassert_false(remappr_cluster_unplace(&no_pool, uid_a, 4), "no pool");
	zassert_equal(cfg.node_count, 1, "map untouched");
	zassert_not_null(remappr_cluster_find(&cfg, uid_a, 4));
}

/* ---- §4a cluster encoder space ------------------------------------------- *
 * Encoders are addressed by index, not by matrix cell, so they get their own
 * first-fit pass above the encoders the coordinator itself owns. */

/* Slider cluster proposal A2: followers' sliders stack above the
 * coordinator's own, ranges never overlap, and a rank resolves within its
 * node's range only. */
ZTEST(cluster_decode, test_place_and_resolve_sliders)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *a = NULL, *b = NULL;
	uint8_t abs = 0U;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 2, 100, 0, &a),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(remappr_cluster_resolve_slider(a, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB, "no sliders placed yet");
	/* floor 1 = the coordinator's own fader. */
	zassert_true(remappr_cluster_place_sliders(&cfg, (struct remappr_cluster_node *)a,
						   2, 8, 1));
	zassert_equal(a->slider_base, 1);

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_b, 6,
					    2, 2, 100, 0, &b),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_true(remappr_cluster_place_sliders(&cfg, (struct remappr_cluster_node *)b,
						   1, 8, 1));
	zassert_equal(b->slider_base, 3, "above a's two");

	zassert_equal(remappr_cluster_resolve_slider(a, 1, &abs), REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 2);
	zassert_equal(remappr_cluster_resolve_slider(b, 0, &abs), REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 3);
	zassert_equal(remappr_cluster_resolve_slider(b, 1, &abs), REMAPPR_CLUSTER_RESOLVE_OOB);
	zassert_equal(remappr_cluster_resolve_slider(NULL, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_NO_NODE);

	/* None to place is fine; past the space is refused and leaves no range. */
	zassert_true(remappr_cluster_place_sliders(&cfg, (struct remappr_cluster_node *)b,
						   0, 8, 1));
	struct remappr_cluster_node *bb = (struct remappr_cluster_node *)b;

	bb->slider_count = 0U;
	zassert_false(remappr_cluster_place_sliders(&cfg, bb, 6, 8, 1), "3 + 6 > 8");
	zassert_equal(bb->slider_count, 0U);
}

ZTEST(cluster_decode, test_place_encoders_stack_above_floor)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *a = NULL, *b = NULL;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 2, 100, 0, &a),
		      REMAPPR_CLUSTER_PLACE_OK);
	/* floor 2 = the coordinator's own two encoders. */
	zassert_true(remappr_cluster_place_encoders(&cfg,
						    (struct remappr_cluster_node *)a,
						    1, 256, 2));
	zassert_equal(a->encoder_base, 2, "first follower sits above our own");

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_b, 6,
					    2, 2, 100, 0, &b),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_true(remappr_cluster_place_encoders(&cfg,
						    (struct remappr_cluster_node *)b,
						    1, 256, 2));
	zassert_not_equal(b->encoder_base, a->encoder_base,
			  "two followers must not share an encoder index");
}

/* Regression: a peer's whole [base, base + count) range is avoided — the old
 * pass assumed every peer held ONE encoder (so a 2-encoder follower's second
 * index was handed out again), and treated a base of 0 as "no range". */
ZTEST(cluster_decode, test_place_encoders_multi_encoder_ranges_are_disjoint)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *a = NULL, *b = NULL;
	uint16_t abs = 0U;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 2, 100, 0, &a),
		      REMAPPR_CLUSTER_PLACE_OK);
	/* floor 0: a coordinator with no encoders of its own. */
	zassert_true(remappr_cluster_place_encoders(&cfg,
						    (struct remappr_cluster_node *)a,
						    2, 256, 0));
	zassert_equal(a->encoder_base, 0, "first follower at the floor");
	zassert_equal(a->encoder_count, 2, "its count is recorded");

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_b, 6,
					    2, 2, 100, 0, &b),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_true(remappr_cluster_place_encoders(&cfg,
						    (struct remappr_cluster_node *)b,
						    2, 256, 0));
	zassert_equal(b->encoder_base, 2, "second follower starts past A's range");

	/* A's indices stay within A; past its count is a drop, not B's encoder. */
	zassert_equal(remappr_cluster_resolve_encoder(a, 1, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 1);
	zassert_equal(remappr_cluster_resolve_encoder(a, 2, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB);
}

/* A node with no encoders claims nothing and never blocks a peer. */
ZTEST(cluster_decode, test_place_encoders_zero_count_is_noop)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *n = NULL;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 2, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_true(remappr_cluster_place_encoders(&cfg,
						    (struct remappr_cluster_node *)n,
						    0, 256, 3));
	zassert_equal(n->encoder_base, 0, "no encoders declared, none claimed");
}

/* Refused rather than wrapped when the range leaves the encoder space. */
ZTEST(cluster_decode, test_place_encoders_refuses_beyond_space)
{
	struct remappr_cluster_config cfg = {.node_count = 0, .nodes = node_pool};
	const struct remappr_cluster_node *n = NULL;

	zassert_equal(remappr_cluster_place(&cfg, ARRAY_SIZE(node_pool), uid_a, 4,
					    2, 2, 100, 0, &n),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_false(remappr_cluster_place_encoders(
			      &cfg, (struct remappr_cluster_node *)n, 4, 5, 2),
		      "2 + 4 > 5");
	zassert_equal(n->encoder_base, 0, "a refused placement claims nothing");
}

ZTEST(cluster_decode, test_resolve_encoder)
{
	struct remappr_cluster_node node = {.encoder_base = 4};
	uint16_t abs = 0xFFFF;

	zassert_equal(remappr_cluster_resolve_encoder(&node, 2, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OK);
	zassert_equal(abs, 6, "base + local index");

	zassert_equal(remappr_cluster_resolve_encoder(NULL, 0, &abs),
		      REMAPPR_CLUSTER_RESOLVE_NO_NODE);

	node.encoder_base = 0xFFFF;
	zassert_equal(remappr_cluster_resolve_encoder(&node, 1, &abs),
		      REMAPPR_CLUSTER_RESOLVE_OOB, "must not wrap the index space");
}

/* ---- TBL_AUTOCORRECT (§5.2-E dictionary) -------------------------------- */

/* A minimal valid trie: chain "het" then a match node. Its structure is the
 * autocorrect suite's business; here it only has to survive the round trip. */
static const uint8_t ac_dict[] = {
	0x00, 'h', 'e', 't', 0x00,
	0x81, 0x03, 0x03, 't', 'h', 'e', 0x00,
};

ZTEST(cluster_decode, test_autocorrect_present)
{
	struct bb b;
	const uint8_t *dict = NULL;
	uint32_t dlen = 0;

	bb_init(&b);
	bb_autocorrect(&b, ac_dict, sizeof(ac_dict));
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_autocorrect(b.buf, b.len, &dict, &dlen),
		      REMAPPR_CONFIG_OK);
	zassert_equal(dlen, sizeof(ac_dict), "whole payload reported");
	zassert_mem_equal(dict, ac_dict, sizeof(ac_dict), "carried verbatim");
	/* Zero-copy: the pointer must land INSIDE the blob, since the matcher
	 * walks it in place rather than owning a copy. */
	zassert_true(dict > b.buf && dict < b.buf + b.len, "points into the blob");
}

ZTEST(cluster_decode, test_autocorrect_absent)
{
	struct bb b;
	const uint8_t *dict = (const uint8_t *)0x1234;
	uint32_t dlen = 99;

	bb_init(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_autocorrect(b.buf, b.len, &dict, &dlen),
		      REMAPPR_CONFIG_OK);
	zassert_is_null(dict, "absent table -> no dictionary");
	zassert_equal(dlen, 0, "absent table -> zero length");
}

ZTEST(cluster_decode, test_autocorrect_empty_clears)
{
	struct bb b;
	const uint8_t *dict = (const uint8_t *)0x1234;
	uint32_t dlen = 99;

	/* An empty table is how an app clears the dictionary without dropping
	 * the table — it must read as "no dictionary", not as an error. */
	bb_init(&b);
	bb_autocorrect(&b, ac_dict, 0);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_autocorrect(b.buf, b.len, &dict, &dlen),
		      REMAPPR_CONFIG_OK);
	zassert_is_null(dict, "empty table -> no dictionary");
	zassert_equal(dlen, 0, "empty table -> zero length");
}

/* ---- F7: the cluster key blanked for CONFIG_SYNC ------------------------- */

static void key_blob(struct bb *b, uint8_t fill)
{
	bb_init(b);
	bb_table_begin(b, REMAPPR_TBL_ALT_REPEAT, 1); /* a table before the key */
	bb_put16(b, 0);
	bb_table_end(b);
	bb_table_begin(b, REMAPPR_TBL_CLUSTER_SEC, 1);
	for (int i = 0; i < REMAPPR_CLUSTER_PSK_LEN; i++) {
		bb_put8(b, fill == 0U ? 0U : (uint8_t)(fill + i));
	}
	bb_table_end(b);
	bb_table_begin(b, REMAPPR_TBL_ALT_REPEAT, 1); /* and one after */
	bb_put16(b, 0);
	bb_table_end(b);
	bb_finalize(b, 2, 1, 9);
}

ZTEST(cluster_decode, test_key_view_crc_and_splice)
{
	struct bb keyed, blank, other;
	uint8_t psk[REMAPPR_CLUSTER_PSK_LEN];
	bool present;

	key_blob(&keyed, 0x40);
	key_blob(&blank, 0);
	key_blob(&other, 0x90);

	/* The identity is the CRC of the blanked blob, from any key. */
	const uint32_t blank_crc = sys_get_le32(&blank.buf[16]);

	zassert_equal(remappr_config_key_view_crc(keyed.buf, keyed.len), blank_crc);
	zassert_equal(remappr_config_key_view_crc(other.buf, other.len), blank_crc);
	zassert_equal(remappr_config_key_view_crc(blank.buf, blank.len), blank_crc);

	/* A blanked key decodes as no key. */
	zassert_ok(remappr_config_decode_cluster_psk(blank.buf, blank.len, psk, &present));
	zassert_false(present, "an all-zero key is no key");

	/* A member puts its own key back; the result validates and is its blob. */
	remappr_config_splice_cluster_psk(blank.buf, blank.len, other.buf, other.len);
	zassert_ok(remappr_blob_validate(blank.buf, blank.len, NULL));
	zassert_mem_equal(blank.buf, other.buf, other.len);

	/* No own key: nothing changes. */
	key_blob(&blank, 0);
	struct bb none;

	key_blob(&none, 0);
	remappr_config_splice_cluster_psk(blank.buf, blank.len, none.buf, none.len);
	zassert_mem_equal(blank.buf, none.buf, none.len);
}
