/*
 * Unit tests for the identity block encoder (lib/identity).
 *
 * Every host recognises a Remappr device from these bytes alone, so the layout
 * is pinned here: header, self-describing fields, trimmed bit sets, optional
 * fields left out, CRC over everything before it, and the size limits.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/crc.h>
#include <remappr/identity.h>

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

static uint8_t buf[REMAPPR_IDENTITY_MAX_LEN];

/* The value of field @p type in an encoded block, or NULL (sets *len). */
static const uint8_t *find_field(const uint8_t *b, uint8_t type, uint8_t *len)
{
	const uint8_t n = b[6];

	for (size_t o = REMAPPR_WIRE_ID_HDR_LEN; o + 2U <= REMAPPR_WIRE_ID_HDR_LEN + n;
	     o += 2U + b[o + 1U]) {
		if (b[o] == type) {
			*len = b[o + 1U];
			return &b[o + 2U];
		}
	}
	return NULL;
}

static void assert_crc(const uint8_t *b, int len)
{
	const uint16_t crc = remappr_crc16_ccitt(b, (size_t)len - 2U);

	zassert_equal(b[len - 2], (uint8_t)crc, "crc lo");
	zassert_equal(b[len - 1], (uint8_t)(crc >> 8), "crc hi");
}

ZTEST(identity, test_minimal_block)
{
	const struct remappr_identity id = {.personality = 1};
	const int len = remappr_identity_encode(&id, buf, sizeof(buf));
	const uint8_t expect_hdr[] = {'R', 'M', 'P', 'R', REMAPPR_WIRE_PROTO_MAJOR,
				      REMAPPR_WIRE_PROTO_MINOR, 3};

	/* Header + one personality field + CRC; nothing unset is sent. */
	zassert_equal(len, 7 + 3 + 2, "len %d", len);
	zassert_mem_equal(buf, expect_hdr, sizeof(expect_hdr));
	zassert_equal(buf[7], REMAPPR_WIRE_ID_PERSONALITY);
	zassert_equal(buf[8], 1);
	zassert_equal(buf[9], 1);
	assert_crc(buf, len);
}

ZTEST(identity, test_full_block)
{
	const struct remappr_identity id = {
		.personality = 4,
		.flags = BIT(REMAPPR_WIRE_IDF_FACTORY_CONFIG) | BIT(REMAPPR_WIRE_IDF_DEV_USB_IDS),
		.hw_caps = 0x01000003U,
		.uid_len = 8,
		.uid = {1, 2, 3, 4, 5, 6, 7, 8},
		.has_cluster = true,
		.cluster_id = 0x1122334455667788ULL,
		.has_fw_version = true,
		.fw_version = {0, 1, 1, 0},
		.has_config_version = true,
		.config_version = 0xA1B2C3D4U,
	};
	const int len = remappr_identity_encode(&id, buf, sizeof(buf));
	uint8_t flen;
	const uint8_t *v;

	zassert_true(len > 0 && len <= (int)REMAPPR_IDENTITY_MAX_LEN, "len %d", len);
	zassert_equal(buf[6], len - 7 - 2, "fields length");
	assert_crc(buf, len);

	v = find_field(buf, REMAPPR_WIRE_ID_FLAGS, &flen);
	zassert_not_null(v);
	zassert_equal(flen, 2, "flags reach bit 8 -> 2 bytes");
	zassert_equal(v[0], BIT(REMAPPR_WIRE_IDF_FACTORY_CONFIG));
	zassert_equal(v[1], 0x01);

	v = find_field(buf, REMAPPR_WIRE_ID_HW_CAPS, &flen);
	zassert_not_null(v);
	zassert_equal(flen, 4);
	zassert_equal(v[0], 0x03);
	zassert_equal(v[3], 0x01);

	v = find_field(buf, REMAPPR_WIRE_ID_UID, &flen);
	zassert_not_null(v);
	zassert_equal(flen, 8);
	zassert_equal(v[7], 8);

	v = find_field(buf, REMAPPR_WIRE_ID_CLUSTER, &flen);
	zassert_not_null(v);
	zassert_equal(flen, 8);
	zassert_equal(v[0], 0x88, "LE");
	zassert_equal(v[7], 0x11);

	v = find_field(buf, REMAPPR_WIRE_ID_FW_VERSION, &flen);
	zassert_not_null(v);
	zassert_equal(flen, 4);
	zassert_equal(v[2], 1);

	v = find_field(buf, REMAPPR_WIRE_ID_CONFIG_VERSION, &flen);
	zassert_not_null(v);
	zassert_equal(flen, 4);
	zassert_equal(v[0], 0xD4, "LE");
}

ZTEST(identity, test_bitset_trimmed)
{
	const struct remappr_identity id = {.flags = BIT(REMAPPR_WIRE_IDF_RELAYS), .hw_caps = 0x80U};
	uint8_t flen;

	zassert_true(remappr_identity_encode(&id, buf, sizeof(buf)) > 0);
	zassert_not_null(find_field(buf, REMAPPR_WIRE_ID_FLAGS, &flen));
	zassert_equal(flen, 1, "bit 7 fits one byte");
	zassert_not_null(find_field(buf, REMAPPR_WIRE_ID_HW_CAPS, &flen));
	zassert_equal(flen, 1);
	zassert_is_null(find_field(buf, REMAPPR_WIRE_ID_UID, &flen), "no uid set");
	zassert_is_null(find_field(buf, REMAPPR_WIRE_ID_CLUSTER, &flen), "no cluster set");
}

ZTEST(identity, test_limits)
{
	struct remappr_identity id = {.personality = 1, .uid_len = 8};

	zassert_equal(remappr_identity_encode(NULL, buf, sizeof(buf)), -EINVAL);
	zassert_equal(remappr_identity_encode(&id, NULL, sizeof(buf)), -EINVAL);
	zassert_equal(remappr_identity_encode(&id, buf, 8), -ENOSPC, "below header + crc");
	zassert_equal(remappr_identity_encode(&id, buf, 7 + 3 + 2), -ENOSPC, "uid does not fit");

	id.uid_len = REMAPPR_IDENTITY_UID_MAX + 1U;
	zassert_equal(remappr_identity_encode(&id, buf, sizeof(buf)), -EINVAL);
}

#if REMAPPR_IDENTITY_NODES_MAX > 0
ZTEST(identity, test_nodes)
{
	struct remappr_identity id = {.personality = 4, .node_count = 2};

	id.nodes[0] = (struct remappr_identity_node){
		.uid = {1, 2, 3, 4, 5, 6, 7, 8}, .personality = 1,
		.state = BIT(REMAPPR_WIRE_IDN_ONLINE) | BIT(REMAPPR_WIRE_IDN_SECURED),
		.short_id = 0x0201};
	id.nodes[1] = (struct remappr_identity_node){.uid = {9}, .personality = 2};

	const int len = remappr_identity_encode(&id, buf, sizeof(buf));

	/* personality, then one 12-byte node field per node, in order. */
	zassert_equal(len, 7 + 3 + 2 * (2 + 12) + 2, "len %d", len);
	zassert_equal(buf[10], REMAPPR_WIRE_ID_NODE);
	zassert_equal(buf[11], REMAPPR_WIRE_ID_NODE_LEN);
	zassert_mem_equal(&buf[12], id.nodes[0].uid, 8);
	zassert_equal(buf[20], 1, "personality");
	zassert_equal(buf[21], 0x03, "online + secured");
	zassert_equal(buf[22], 0x01, "short_id LE");
	zassert_equal(buf[23], 0x02);
	zassert_equal(buf[24], REMAPPR_WIRE_ID_NODE);
	zassert_equal(buf[26], 9);
	zassert_equal(buf[35], 0, "offline");
	assert_crc(buf, len);

	/* Every node fits the declared report size. */
	id.node_count = REMAPPR_IDENTITY_NODES_MAX;
	id.uid_len = 8;
	id.has_cluster = id.has_fw_version = id.has_config_version = true;
	id.flags = UINT32_MAX;
	id.hw_caps = UINT32_MAX;
	zassert_true(remappr_identity_encode(&id, buf, sizeof(buf)) > 0);

	id.node_count = REMAPPR_IDENTITY_NODES_MAX + 1U;
	zassert_equal(remappr_identity_encode(&id, buf, sizeof(buf)), -EINVAL);
}

ZTEST(identity, test_uid_parse)
{
	const struct remappr_identity id = {
		.personality = 1, .uid_len = 8, .uid = {8, 7, 6, 5, 4, 3, 2, 1},
		.has_fw_version = true};
	uint8_t uid[REMAPPR_IDENTITY_UID_MAX] = {0};
	const int len = remappr_identity_encode(&id, buf, sizeof(buf));

	zassert_equal(remappr_identity_uid(buf, (size_t)len, uid), 8);
	zassert_mem_equal(uid, id.uid, 8);
	/* Zero padding after the CRC (a fixed-size report) is ignored. */
	zassert_equal(remappr_identity_uid(buf, sizeof(buf), uid), 8);

	buf[len - 1] ^= 1U;
	zassert_equal(remappr_identity_uid(buf, (size_t)len, uid), -EINVAL, "bad crc");
	buf[len - 1] ^= 1U;
	zassert_equal(remappr_identity_uid(buf, (size_t)len - 1U, uid), -EINVAL, "short");
	buf[0] = 'X';
	zassert_equal(remappr_identity_uid(buf, (size_t)len, uid), -EINVAL, "magic");

	const struct remappr_identity none = {.personality = 1};
	const int n = remappr_identity_encode(&none, buf, sizeof(buf));

	zassert_equal(remappr_identity_uid(buf, (size_t)n, uid), -EINVAL, "no uid");
}

ZTEST(identity, test_read_nodes)
{
	struct remappr_identity id = {
		.personality = 1, .flags = BIT(REMAPPR_WIRE_IDF_COORDINATOR), .node_count = 2};
	struct remappr_identity_node got[2];
	uint32_t flags;

	id.nodes[0] = (struct remappr_identity_node){
		.uid = {1, 2, 3}, .personality = 1, .state = BIT(REMAPPR_WIRE_IDN_MEMBER),
		.short_id = 0x0102};
	id.nodes[1] = (struct remappr_identity_node){.uid = {4}, .personality = 2};
	const int len = remappr_identity_encode(&id, buf, sizeof(buf));

	zassert_equal(remappr_identity_read_nodes(buf, (size_t)len, &flags, got, 2), 2);
	zassert_equal(flags, BIT(REMAPPR_WIRE_IDF_COORDINATOR));
	zassert_mem_equal(got[0].uid, id.nodes[0].uid, REMAPPR_IDENTITY_UID_MAX);
	zassert_equal(got[0].state, BIT(REMAPPR_WIRE_IDN_MEMBER));
	zassert_equal(got[0].short_id, 0x0102);
	zassert_equal(got[1].personality, 2);
	zassert_equal(remappr_identity_read_nodes(buf, (size_t)len, &flags, got, 1), 1,
		      "the rest skipped");
	zassert_equal(remappr_identity_read_nodes(buf, (size_t)len, &flags, NULL, 0), 0);

	buf[len - 1] ^= 1U;
	zassert_equal(remappr_identity_read_nodes(buf, (size_t)len, &flags, got, 2), -EINVAL,
		      "bad crc");

	const struct remappr_identity none = {.personality = 1};
	const int n = remappr_identity_encode(&none, buf, sizeof(buf));

	zassert_equal(remappr_identity_read_nodes(buf, (size_t)n, &flags, got, 2), 0);
	zassert_equal(flags, 0U, "no flags field");
}
#endif

ZTEST_SUITE(identity, NULL, NULL, NULL, NULL, NULL);
