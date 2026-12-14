/*
 * ROUTE_UPDATE serde (§11/§12): the short-ID allocation request/grant payloads
 * round-trip byte-exactly, and decode rejects bad kinds / wrong lengths.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/node_route.h>

ZTEST(node_proto_route, test_request_roundtrip)
{
	struct remappr_route_update req = {
		.kind = REMAPPR_ROUTE_REQUEST,
		.origin_node_id = 0x1234,
		.nonce = 0x07,
		.short_id = 0, /* unused in a request */
	};
	uint8_t wire[REMAPPR_ROUTE_WIRE_MAX];
	int n = remappr_route_encode(&req, wire, sizeof(wire));

	zassert_equal(n, REMAPPR_ROUTE_REQUEST_WIRE);
	zassert_equal(wire[0], REMAPPR_ROUTE_REQUEST);
	zassert_equal(wire[1], 0x34, "origin LE low");
	zassert_equal(wire[2], 0x12, "origin LE high");
	zassert_equal(wire[3], 0x07, "nonce");

	struct remappr_route_update out;

	zassert_equal(remappr_route_decode(wire, n, &out), REMAPPR_NP_OK);
	zassert_equal(out.kind, REMAPPR_ROUTE_REQUEST);
	zassert_equal(out.origin_node_id, 0x1234);
	zassert_equal(out.nonce, 0x07);
	zassert_equal(out.short_id, 0, "request decodes short_id as 0");
}

ZTEST(node_proto_route, test_grant_roundtrip)
{
	struct remappr_route_update grant = {
		.kind = REMAPPR_ROUTE_GRANT,
		.origin_node_id = 0xABCD,
		.nonce = 0x02,
		.short_id = 0x0042,
	};
	uint8_t wire[REMAPPR_ROUTE_WIRE_MAX];
	int n = remappr_route_encode(&grant, wire, sizeof(wire));

	zassert_equal(n, REMAPPR_ROUTE_GRANT_WIRE);
	zassert_equal(wire[4], 0x42, "short_id LE low");
	zassert_equal(wire[5], 0x00, "short_id LE high");

	struct remappr_route_update out;

	zassert_equal(remappr_route_decode(wire, n, &out), REMAPPR_NP_OK);
	zassert_equal(out.kind, REMAPPR_ROUTE_GRANT);
	zassert_equal(out.origin_node_id, 0xABCD);
	zassert_equal(out.nonce, 0x02);
	zassert_equal(out.short_id, 0x0042);
}

/* A relay hands a departed child's id back to the main: same layout as a GRANT,
 * its own kind byte. */
ZTEST(node_proto_route, test_release_roundtrip)
{
	struct remappr_route_update rel = {
		.kind = REMAPPR_ROUTE_RELEASE,
		.origin_node_id = 0x0102,
		.nonce = 0x01,
		.short_id = 0x0017,
	};
	uint8_t wire[REMAPPR_ROUTE_WIRE_MAX];
	int n = remappr_route_encode(&rel, wire, sizeof(wire));

	zassert_equal(n, REMAPPR_ROUTE_RELEASE_WIRE);
	zassert_equal(wire[0], REMAPPR_ROUTE_RELEASE);
	zassert_equal(wire[4], 0x17, "short_id LE low");
	zassert_equal(wire[5], 0x00, "short_id LE high");

	struct remappr_route_update out;

	zassert_equal(remappr_route_decode(wire, n, &out), REMAPPR_NP_OK);
	zassert_equal(out.kind, REMAPPR_ROUTE_RELEASE);
	zassert_equal(out.origin_node_id, 0x0102);
	zassert_equal(out.nonce, 0x01);
	zassert_equal(out.short_id, 0x0017);

	/* Truncated to request length -> rejected. */
	zassert_equal(remappr_route_decode(wire, REMAPPR_ROUTE_REQUEST_WIRE, &out),
		      REMAPPR_NP_EINVAL);
}

ZTEST(node_proto_route, test_decode_rejects_bad)
{
	struct remappr_route_update out;
	uint8_t buf[REMAPPR_ROUTE_WIRE_MAX] = {0};

	/* Unknown kind. */
	buf[0] = 0x7F;
	zassert_equal(remappr_route_decode(buf, REMAPPR_ROUTE_REQUEST_WIRE, &out),
		      REMAPPR_NP_EINVAL);

	/* Right kind, wrong length (grant length for a request). */
	buf[0] = REMAPPR_ROUTE_REQUEST;
	zassert_equal(remappr_route_decode(buf, REMAPPR_ROUTE_GRANT_WIRE, &out),
		      REMAPPR_NP_EINVAL);

	/* Grant truncated to request length. */
	buf[0] = REMAPPR_ROUTE_GRANT;
	zassert_equal(remappr_route_decode(buf, REMAPPR_ROUTE_REQUEST_WIRE, &out),
		      REMAPPR_NP_EINVAL);

	/* Empty / NULL. */
	zassert_equal(remappr_route_decode(buf, 0, &out), REMAPPR_NP_EINVAL);
	zassert_equal(remappr_route_decode(NULL, 4, &out), REMAPPR_NP_EINVAL);
}

ZTEST(node_proto_route, test_encode_guards)
{
	struct remappr_route_update grant = {
		.kind = REMAPPR_ROUTE_GRANT, .short_id = 1,
	};
	uint8_t small[REMAPPR_ROUTE_REQUEST_WIRE];

	/* Grant needs more room than a request buffer. */
	zassert_equal(remappr_route_encode(&grant, small, sizeof(small)),
		      REMAPPR_NP_ENOSPC);

	struct remappr_route_update bad = {.kind = 9};
	uint8_t buf[REMAPPR_ROUTE_WIRE_MAX];

	zassert_equal(remappr_route_encode(&bad, buf, sizeof(buf)),
		      REMAPPR_NP_EINVAL);
}

ZTEST_SUITE(node_proto_route, NULL, NULL, NULL, NULL, NULL);
