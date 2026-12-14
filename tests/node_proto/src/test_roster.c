// pattern-check: skip — ztest fixtures for the §5 roster serde/table ops,
// same shape as test_route.c; no GoF abstraction in test code.
/*
 * §5 cluster roster — serde round-trip, golden bytes, capacity clamp and the
 * upsert/remove change-signal semantics (lib/node_proto/roster.c).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <string.h>

#include <remappr/node_roster.h>

ZTEST_SUITE(node_roster, NULL, NULL, NULL, NULL, NULL);

ZTEST(node_roster, test_golden_encode)
{
	struct remappr_roster r = {
		.main_id = 0x0102,
		.epoch = 7,
	};

	zassert_true(remappr_roster_upsert(&r, 0x0102, 0x12, 0x01));
	zassert_true(remappr_roster_upsert(&r, 0x0203, 0x04, 0x00));

	uint8_t out[64];
	int n = remappr_roster_encode(&r, out, sizeof(out));

	zassert_equal(n, 6 + 2 * 4);
	/* Frozen wire bytes: ver, epoch, main LE, count, rsvd, entries. */
	const uint8_t golden[] = {
		0x01, 0x07, 0x02, 0x01, 0x02, 0x00,
		0x02, 0x01, 0x12, 0x01, /* main: id 0x0102 role 0x12 pers 1 */
		0x03, 0x02, 0x04, 0x00, /* member: id 0x0203 FOLLOWER */
	};

	zassert_mem_equal(out, golden, sizeof(golden));
}

/* §5.1: the coordinator's cluster id rides after the entries behind flag
 * bit 0 (the old reserved byte, which old readers ignore). */
ZTEST(node_roster, test_cluster_tail)
{
	struct remappr_roster r = {
		.main_id = 0x0001, .epoch = 3,
		.has_cluster = true, .cluster_id = 0x0102030405060708ULL,
		.id_source = 1,
	};

	zassert_true(remappr_roster_upsert(&r, 0x0001, 0x12, 0x01));

	uint8_t out[64];
	int n = remappr_roster_encode(&r, out, sizeof(out));
	const uint8_t golden[] = {
		0x01, 0x03, 0x01, 0x00, 0x01, 0x01, /* flags: CLUSTER */
		0x01, 0x00, 0x12, 0x01,
		0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x01,
	};

	zassert_equal(n, sizeof(golden));
	zassert_mem_equal(out, golden, sizeof(golden));

	struct remappr_roster back;

	/* A MAC after the tail is ignored. */
	memset(&out[n], 0xEE, 8);
	zassert_equal(remappr_roster_decode(out, (size_t)n + 8U, &back), 0);
	zassert_true(back.has_cluster);
	zassert_equal(back.cluster_id, 0x0102030405060708ULL);
	zassert_equal(back.id_source, 1);

	/* Without the flag the next bytes are not a cluster id. */
	out[5] = 0;
	zassert_equal(remappr_roster_decode(out, (size_t)n, &back), 0);
	zassert_false(back.has_cluster);
	zassert_equal(back.cluster_id, 0U);

	/* A short tail reads as none. */
	out[5] = 1;
	zassert_equal(remappr_roster_decode(out, (size_t)n - 1U, &back), 0);
	zassert_false(back.has_cluster);
}

/* §5.5: the coordinator's config identity rides after the cluster tail, or
 * straight after the entries when there is no cluster id. */
ZTEST(node_roster, test_config_tail)
{
	struct remappr_roster r = {
		.main_id = 0x0001, .epoch = 3,
		.has_cluster = true, .cluster_id = 0x0102030405060708ULL, .id_source = 1,
		.has_config = true, .config_version = 0x00000096U, .config_crc = 0xA1B2C3D4U,
	};

	zassert_true(remappr_roster_upsert(&r, 0x0001, 0x12, 0x01));

	uint8_t out[64];
	int n = remappr_roster_encode(&r, out, sizeof(out));
	const uint8_t golden[] = {
		0x01, 0x03, 0x01, 0x00, 0x01, 0x03, /* flags: CLUSTER | CONFIG */
		0x01, 0x00, 0x12, 0x01,
		0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x01,
		0x96, 0x00, 0x00, 0x00, 0xD4, 0xC3, 0xB2, 0xA1,
	};

	zassert_equal(n, sizeof(golden));
	zassert_mem_equal(out, golden, sizeof(golden));

	struct remappr_roster back;

	memset(&out[n], 0xEE, 8); /* a MAC after the tail is ignored */
	zassert_equal(remappr_roster_decode(out, (size_t)n + 8U, &back), 0);
	zassert_true(back.has_config);
	zassert_equal(back.config_version, 0x96U);
	zassert_equal(back.config_crc, 0xA1B2C3D4U);

	/* A short config tail reads as none. */
	zassert_equal(remappr_roster_decode(out, (size_t)n - 1U, &back), 0);
	zassert_false(back.has_config);

	/* No cluster id: the config tail follows the entries. */
	r.has_cluster = false;
	n = remappr_roster_encode(&r, out, sizeof(out));
	zassert_equal(n, 10 + 8);
	zassert_equal(remappr_roster_decode(out, (size_t)n, &back), 0);
	zassert_false(back.has_cluster);
	zassert_true(back.has_config);
	zassert_equal(back.config_crc, 0xA1B2C3D4U);
}

ZTEST(node_roster, test_roundtrip)
{
	struct remappr_roster r = { .main_id = 0xBEEF, .epoch = 200 };

	for (uint16_t i = 1; i <= 5; i++) {
		zassert_true(remappr_roster_upsert(&r, i, 0x04, (uint8_t)i));
	}

	uint8_t wire[128];
	int n = remappr_roster_encode(&r, wire, sizeof(wire));

	zassert_true(n > 0);

	struct remappr_roster back;

	zassert_equal(remappr_roster_decode(wire, (size_t)n, &back), 0);
	zassert_equal(back.main_id, 0xBEEF);
	zassert_equal(back.epoch, 200);
	zassert_equal(back.count, 5);
	for (uint16_t i = 1; i <= 5; i++) {
		const struct remappr_roster_entry *e =
			remappr_roster_find(&back, i);

		zassert_not_null(e);
		zassert_equal(e->role, 0x04);
		zassert_equal(e->personality, (uint8_t)i);
	}
}

ZTEST(node_roster, test_upsert_change_signal)
{
	struct remappr_roster r = { 0 };

	zassert_true(remappr_roster_upsert(&r, 7, 0x04, 0), "new entry = change");
	zassert_false(remappr_roster_upsert(&r, 7, 0x04, 0), "same = no change");
	zassert_true(remappr_roster_upsert(&r, 7, 0x02, 0), "role diff = change");
	zassert_equal(r.count, 1);

	/* Fill to capacity; the newcomer past the cap is dropped, not an error. */
	for (uint16_t i = 100; r.count < REMAPPR_ROSTER_MAX; i++) {
		zassert_true(remappr_roster_upsert(&r, i, 0x04, 0));
	}
	zassert_false(remappr_roster_upsert(&r, 999, 0x04, 0),
		      "full table drops the newcomer");
	zassert_is_null(remappr_roster_find(&r, 999));

	/* Removal frees a slot and signals presence correctly. */
	zassert_true(remappr_roster_remove(&r, 7));
	zassert_false(remappr_roster_remove(&r, 7));
	zassert_equal(r.count, REMAPPR_ROSTER_MAX - 1);
	zassert_true(remappr_roster_upsert(&r, 999, 0x04, 0));
}

ZTEST(node_roster, test_decode_rejects_garbage)
{
	struct remappr_roster r = { .main_id = 1, .epoch = 1, .count = 0 };
	uint8_t wire[64] = { 0x01, 0x00, 0x00, 0x00, 0x02, 0x00 };

	/* Header claims 2 entries but carries none. */
	zassert_equal(remappr_roster_decode(wire, 6, &r), -1);
	/* Unknown version. */
	wire[0] = 0x09;
	zassert_equal(remappr_roster_decode(wire, sizeof(wire), &r), -1);
	/* Too short for the fixed header. */
	wire[0] = 0x01;
	zassert_equal(remappr_roster_decode(wire, 5, &r), -1);
	/* A failed decode leaves the cache untouched. */
	zassert_equal(r.main_id, 1);
	zassert_equal(r.epoch, 1);
}

ZTEST(node_roster, test_decode_clamps_count)
{
	/* A snapshot from a build with a larger cap decodes, clamped. */
	uint8_t wire[6 + 32 * 4] = { 0x01, 0x01, 0x01, 0x00, 32, 0x00 };

	for (uint16_t i = 0; i < 32; i++) {
		wire[6 + i * 4] = (uint8_t)(i + 1);
		wire[6 + i * 4 + 2] = 0x04;
	}

	struct remappr_roster r;

	zassert_equal(remappr_roster_decode(wire, sizeof(wire), &r), 0);
	zassert_equal(r.count, REMAPPR_ROSTER_MAX);
}
