/*
 * node_proto HELLO — payload (de)serialization, the variable-length UID, the
 * golden wire vector, end-to-end carriage inside a CONTROL frame, and protocol
 * version negotiation (§12/§36).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_proto.h>

#include "golden_frames.h"

static void expect_eq(const struct remappr_hello *a,
		      const struct remappr_hello *b)
{
	zassert_equal(a->proto_min, b->proto_min);
	zassert_equal(a->proto_max, b->proto_max);
	zassert_equal(a->caps, b->caps);
	zassert_equal(a->port_count, b->port_count);
	zassert_equal(a->max_baud, b->max_baud);
	zassert_equal(a->uid_len, b->uid_len);
	zassert_mem_equal(a->uid, b->uid, REMAPPR_HELLO_UID_MAX, "uid mismatch");
}

ZTEST(node_proto_hello, test_encode_decode_roundtrip)
{
	for (uint8_t uid_len = 0; uid_len <= REMAPPR_HELLO_UID_MAX; uid_len++) {
		struct remappr_hello in = {
			.proto_min = 1,
			.proto_max = (uint16_t)(1 + uid_len),
			.caps = 0xA5A5u ^ uid_len,
			.port_count = uid_len,
			.max_baud = 1000000u * (uid_len + 1u),
			.uid_len = uid_len,
		};
		uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
		struct remappr_hello out;
		int n;

		for (uint8_t i = 0; i < uid_len; i++) {
			in.uid[i] = (uint8_t)(0x10 + i);
		}

		n = remappr_hello_encode(&in, buf, sizeof(buf));
		zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + uid_len, "len %d", n);
		zassert_equal(remappr_hello_decode(buf, n, &out), REMAPPR_NP_OK);
		expect_eq(&in, &out);
	}
}

ZTEST(node_proto_hello, test_matches_golden)
{
	struct remappr_hello h = {
		.proto_min = 1,
		.proto_max = 1,
		.caps = REMAPPR_NODE_CAP_RGB | REMAPPR_NODE_CAP_BATTERY | REMAPPR_NODE_CAP_ENCODER,
		.port_count = 2,
		.max_baud = 4000000,
		.uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, 0xEF},
	};
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_hello_encode(&h, buf, sizeof(buf));

	zassert_equal(n, GOLDEN_HELLO_PAYLOAD_LEN);
	zassert_mem_equal(buf, golden_hello_payload, n, "HELLO wire drifted");
}

ZTEST(node_proto_hello, test_decode_golden)
{
	struct remappr_hello h;
	uint8_t uid[4] = {0xDE, 0xAD, 0xBE, 0xEF};

	zassert_equal(remappr_hello_decode(golden_hello_payload,
					   GOLDEN_HELLO_PAYLOAD_LEN, &h),
		      REMAPPR_NP_OK);
	zassert_equal(h.proto_min, 1);
	zassert_equal(h.proto_max, 1);
	zassert_equal(h.caps,
		      REMAPPR_NODE_CAP_RGB | REMAPPR_NODE_CAP_BATTERY | REMAPPR_NODE_CAP_ENCODER);
	zassert_equal(h.port_count, 2);
	zassert_equal(h.max_baud, 4000000);
	zassert_equal(h.uid_len, 4);
	zassert_mem_equal(h.uid, uid, 4, "uid");
}

/* HELLO carried as the payload of a CONTROL(type=HELLO) frame — the real path. */
ZTEST(node_proto_hello, test_hello_over_control_frame)
{
	struct remappr_hello hello = {
		.proto_min = 1, .proto_max = 3,
		.caps = REMAPPR_NODE_CAP_DISPLAY | REMAPPR_NODE_CAP_POINTER,
		.port_count = 4, .max_baud = 1000000, .uid_len = 8,
		.uid = {1, 2, 3, 4, 5, 6, 7, 8},
	};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
	struct remappr_ctrl_header h, out_h;
	const uint8_t *out_pl;
	struct remappr_hello out_hello;
	int plen, n;

	plen = remappr_hello_encode(&hello, payload, sizeof(payload));
	zassert_true(plen > 0);

	h = (struct remappr_ctrl_header){
		.len = (uint16_t)plen, .type = REMAPPR_PKT_HELLO,
		.src = 0x0005, .dst = REMAPPR_CTRL_BROADCAST, .seq = 1, .hop_limit = 1,
	};
	n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));
	zassert_true(n > 0);

	zassert_equal(remappr_ctrl_deframe(frame, n, scratch, sizeof(scratch),
					   &out_h, &out_pl),
		      REMAPPR_NP_OK);
	zassert_equal(out_h.type, REMAPPR_PKT_HELLO);
	zassert_equal(remappr_hello_decode(out_pl, out_h.len, &out_hello),
		      REMAPPR_NP_OK);
	expect_eq(&hello, &out_hello);
}

ZTEST(node_proto_hello, test_decode_rejects_short)
{
	struct remappr_hello h;

	zassert_equal(remappr_hello_decode(golden_hello_payload,
					   REMAPPR_HELLO_WIRE_MIN - 1, &h),
		      REMAPPR_NP_ETOOSHORT);
}

ZTEST(node_proto_hello, test_decode_rejects_bad_uid_len)
{
	uint8_t buf[REMAPPR_HELLO_WIRE_MIN] = {0};
	struct remappr_hello h;

	buf[13] = REMAPPR_HELLO_UID_MAX + 1; /* uid_len overflows */
	zassert_equal(remappr_hello_decode(buf, sizeof(buf), &h),
		      REMAPPR_NP_EINVAL);
}

ZTEST(node_proto_hello, test_encode_enospc)
{
	struct remappr_hello h = {.proto_min = 1, .proto_max = 1, .uid_len = 4};
	uint8_t small[REMAPPR_HELLO_WIRE_MIN]; /* one short of 14 + 4 */

	zassert_equal(remappr_hello_encode(&h, small, sizeof(small)),
		      REMAPPR_NP_ENOSPC);
}

ZTEST(node_proto_hello, test_negotiate)
{
	/* Overlapping ranges -> highest common. */
	zassert_equal(remappr_proto_negotiate(1, 3, 2, 5), 3);
	zassert_equal(remappr_proto_negotiate(2, 5, 1, 3), 3);
	zassert_equal(remappr_proto_negotiate(1, 1, 1, 1), 1);
	zassert_equal(remappr_proto_negotiate(1, 9, 4, 4), 4);

	/* Disjoint ranges -> no common version (§36 IDLE). */
	zassert_equal(remappr_proto_negotiate(1, 2, 3, 4), REMAPPR_NP_EVERSION);
	zassert_equal(remappr_proto_negotiate(5, 6, 1, 2), REMAPPR_NP_EVERSION);

	/* Malformed ranges. */
	zassert_equal(remappr_proto_negotiate(3, 1, 1, 2), REMAPPR_NP_EINVAL);
}

ZTEST_SUITE(node_proto_hello, NULL, NULL, NULL, NULL, NULL);
