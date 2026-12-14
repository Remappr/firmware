/*
 * node_proto NODE_DESCRIPTOR — the relay's re-statement of a descendant's HELLO,
 * tagged with the short-id the main granted it (§12/§N4c multi-hop identity).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_proto.h>

static struct remappr_node_desc sample(void)
{
	struct remappr_node_desc d = {
		.short_id = 7,
		.hello = {
			.proto_min = 1, .proto_max = 1,
			.caps = REMAPPR_NODE_CAP_POSITION | REMAPPR_NODE_CAP_GEOMETRY,
			.port_count = 2, .max_baud = 1000000, .uid_len = 5,
			.uid = {0x11, 0x22, 0x33, 0x44, 0x55},
			.has_geometry = true,
			.rows = 4, .cols = 6, .encoder_count = 1, .pointer_count = 0,
		},
	};

	return d;
}

/* The descendant's identity AND its declared geometry survive the extra hop. */
ZTEST(node_proto_node_desc, test_roundtrip)
{
	struct remappr_node_desc in = sample();
	struct remappr_node_desc out;
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_node_desc_encode(&in, buf, sizeof(buf));

	zassert_equal(n, (int)(2 + REMAPPR_HELLO_WIRE_MIN + in.hello.uid_len +
			       REMAPPR_HELLO_GEOM_WIRE), "len %d", n);
	zassert_equal(remappr_node_desc_decode(buf, n, &out), REMAPPR_NP_OK);
	zassert_equal(out.short_id, in.short_id);
	zassert_equal(out.hello.caps, in.hello.caps);
	zassert_equal(out.hello.uid_len, in.hello.uid_len);
	zassert_mem_equal(out.hello.uid, in.hello.uid, in.hello.uid_len, "uid");
	zassert_true(out.hello.has_geometry);
	zassert_equal(out.hello.rows, 4);
	zassert_equal(out.hello.cols, 6);
	zassert_equal(out.hello.encoder_count, 1);
}

/* A pre-geometry descendant relays fine — identity without a declaration. */
ZTEST(node_proto_node_desc, test_roundtrip_without_geometry)
{
	struct remappr_node_desc in = sample();
	struct remappr_node_desc out;
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	int n;

	in.hello.caps = REMAPPR_NODE_CAP_POSITION;
	in.hello.has_geometry = false;

	n = remappr_node_desc_encode(&in, buf, sizeof(buf));
	zassert_equal(n, (int)(2 + REMAPPR_HELLO_WIRE_MIN + in.hello.uid_len),
		      "len %d", n);
	zassert_equal(remappr_node_desc_decode(buf, n, &out), REMAPPR_NP_OK);
	zassert_equal(out.short_id, in.short_id);
	zassert_false(out.hello.has_geometry);
	zassert_mem_equal(out.hello.uid, in.hello.uid, in.hello.uid_len, "uid");
}

ZTEST(node_proto_node_desc, test_decode_rejects_short)
{
	struct remappr_node_desc in = sample();
	struct remappr_node_desc out;
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_node_desc_encode(&in, buf, sizeof(buf));

	zassert_true(n > 0);
	zassert_equal(remappr_node_desc_decode(buf, REMAPPR_NODE_DESC_WIRE_MIN - 1,
					       &out),
		      REMAPPR_NP_ETOOSHORT);
	/* A body cut inside the UID is the HELLO decoder's short, not a partial read. */
	zassert_equal(remappr_node_desc_decode(buf, REMAPPR_NODE_DESC_WIRE_MIN + 1,
					       &out),
		      REMAPPR_NP_ETOOSHORT);
}

ZTEST(node_proto_node_desc, test_encode_enospc)
{
	struct remappr_node_desc in = sample();
	uint8_t small[REMAPPR_NODE_DESC_WIRE_MIN];

	zassert_equal(remappr_node_desc_encode(&in, small, sizeof(small)),
		      REMAPPR_NP_ENOSPC);
	zassert_equal(remappr_node_desc_encode(&in, small, 1), REMAPPR_NP_ENOSPC);
	zassert_equal(remappr_node_desc_encode(NULL, small, sizeof(small)),
		      REMAPPR_NP_EINVAL);
}

ZTEST_SUITE(node_proto_node_desc, NULL, NULL, NULL, NULL, NULL);
