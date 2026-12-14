/*
 * node_proto HELLO — payload (de)serialization, the variable-length UID, the
 * golden wire vector, end-to-end carriage inside a CONTROL frame, and protocol
 * version negotiation (§12/§36).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

/* §N4c self-describing join: the geometry tail rides after the UID, gated by the
 * capability bit — a full round-trip carries rows/cols/encoder/pointer counts. */
ZTEST(node_proto_hello, test_geometry_tail_roundtrip)
{
	struct remappr_hello in = {
		.proto_min = 1, .proto_max = 1,
		.caps = REMAPPR_NODE_CAP_POSITION | REMAPPR_NODE_CAP_GEOMETRY,
		.port_count = 1, .max_baud = 1000000, .uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, 0xEF},
		.has_geometry = true,
		.rows = 5, .cols = 7, .encoder_count = 2, .pointer_count = 1,
	};
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	struct remappr_hello out;
	int n = remappr_hello_encode(&in, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 4 + REMAPPR_HELLO_GEOM_WIRE,
		      "len %d", n);
	zassert_equal(remappr_hello_decode(buf, n, &out), REMAPPR_NP_OK);
	expect_eq(&in, &out);
	zassert_true(out.has_geometry);
	zassert_equal(out.rows, 5);
	zassert_equal(out.cols, 7);
	zassert_equal(out.encoder_count, 2);
	zassert_equal(out.pointer_count, 1);
}

/* An old peer sends the bare UID body: no cap bit, no tail. The decode must report
 * has_geometry false with the fields zeroed, so a coordinator falls back to the
 * static map instead of placing a phantom 0x0 node. */
ZTEST(node_proto_hello, test_no_geometry_when_cap_absent)
{
	struct remappr_hello in = {
		.proto_min = 1, .proto_max = 1,
		.caps = REMAPPR_NODE_CAP_POSITION, /* no CAP_GEOMETRY */
		.port_count = 1, .max_baud = 1000000, .uid_len = 4,
		.uid = {1, 2, 3, 4},
	};
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	struct remappr_hello out;
	int n = remappr_hello_encode(&in, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 4, "tail must not ride");
	zassert_equal(remappr_hello_decode(buf, n, &out), REMAPPR_NP_OK);
	zassert_false(out.has_geometry);
	zassert_equal(out.rows, 0);
	zassert_equal(out.cols, 0);
}

/* Cap bit set but the tail truncated (a clipped frame): geometry is dropped
 * rather than half-read — the body still decodes so the join proceeds in mode B. */
ZTEST(node_proto_hello, test_truncated_geometry_tail_ignored)
{
	struct remappr_hello in = {
		.proto_min = 1, .proto_max = 1,
		.caps = REMAPPR_NODE_CAP_GEOMETRY,
		.port_count = 1, .max_baud = 1000000, .uid_len = 4,
		.uid = {1, 2, 3, 4},
		.has_geometry = true, .rows = 4, .cols = 4,
	};
	uint8_t buf[REMAPPR_CTRL_MAX_PAYLOAD];
	struct remappr_hello out;
	int n = remappr_hello_encode(&in, buf, sizeof(buf));

	zassert_true(n > 0);
	zassert_equal(remappr_hello_decode(buf, (size_t)n - 1, &out), REMAPPR_NP_OK);
	zassert_false(out.has_geometry);
	zassert_equal(out.rows, 0);
}

/* Slider tail (slider cluster proposal A2): after the geometry tail, or right
 * after the UID without one; read only with the bit and the byte. */
ZTEST(node_proto_hello, test_slider_tail)
{
	struct remappr_hello in = {
		.proto_min = 1, .proto_max = 1,
		.caps = REMAPPR_NODE_CAP_GEOMETRY | REMAPPR_NODE_CAP_SLIDERS,
		.uid_len = 4, .uid = {1, 2, 3, 4},
		.has_geometry = true, .rows = 4, .cols = 5, .encoder_count = 1,
		.has_sliders = true, .slider_count = 2,
	};
	uint8_t buf[REMAPPR_HELLO_WIRE_MAX];
	struct remappr_hello out;
	int n = remappr_hello_encode(&in, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 4 + REMAPPR_HELLO_GEOM_WIRE + 1);
	zassert_equal(buf[n - 1], 2, "the count is the last byte");
	zassert_ok(remappr_hello_decode(buf, n, &out));
	zassert_true(out.has_geometry);
	zassert_equal(out.rows, 4);
	zassert_true(out.has_sliders);
	zassert_equal(out.slider_count, 2);

	/* Truncated by the slider byte: geometry still reads, sliders do not. */
	zassert_ok(remappr_hello_decode(buf, n - 1, &out));
	zassert_true(out.has_geometry);
	zassert_false(out.has_sliders);

	/* Without geometry the byte follows the UID. */
	in.caps = REMAPPR_NODE_CAP_SLIDERS;
	in.has_geometry = false;
	n = remappr_hello_encode(&in, buf, sizeof(buf));
	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 4 + 1);
	zassert_ok(remappr_hello_decode(buf, n, &out));
	zassert_false(out.has_geometry);
	zassert_true(out.has_sliders);
	zassert_equal(out.slider_count, 2);

	/* A peer without the bit: the byte is not a slider count. */
	in.caps = 0U;
	n = remappr_hello_encode(&in, buf, sizeof(buf));
	zassert_ok(remappr_hello_decode(buf, n, &out));
	zassert_false(out.has_sliders);
	zassert_equal(out.slider_count, 0);
}

/* §9.3: the cluster and side tails follow the slider tail, each gated by its
 * cap bit; the bytes and offsets are frozen. */
ZTEST(node_proto_hello, test_cluster_and_side_tails)
{
	struct remappr_hello in = {
		.proto_min = 1, .proto_max = 1,
		.caps = REMAPPR_NODE_CAP_SLIDERS | REMAPPR_NODE_CAP_CLUSTER_ID |
			REMAPPR_NODE_CAP_SIDE,
		.uid_len = 8, .uid = {1, 2, 3, 4, 5, 6, 7, 8},
		.has_sliders = true, .slider_count = 3,
		.has_cluster = true, .cluster_id = 0x1122334455667788ULL,
		.id_source = 2, .function_bits = 0x0000000FU,
		.fw_major = 1, .fw_minor = 2, .fw_patch = 3,
		.has_side = true, .side = 1, .side_source = 3,
	};
	uint8_t buf[REMAPPR_HELLO_WIRE_MAX];
	struct remappr_hello out;
	int n = remappr_hello_encode(&in, buf, sizeof(buf));
	const uint8_t tail[] = {
		3,                                              /* slider_count */
		0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, /* cluster_id LE */
		2,                                              /* id_source */
		0x0F, 0, 0, 0,                                  /* function_bits */
		1, 2, 3,                                        /* fw version */
		1, 3,                                           /* side, side_source */
	};

	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 8 + sizeof(tail));
	zassert_mem_equal(&buf[REMAPPR_HELLO_WIRE_MIN + 8], tail, sizeof(tail));
	zassert_ok(remappr_hello_decode(buf, n, &out));
	zassert_true(out.has_sliders);
	zassert_true(out.has_cluster);
	zassert_equal(out.cluster_id, 0x1122334455667788ULL);
	zassert_equal(out.id_source, 2);
	zassert_equal(out.function_bits, 0x0F);
	zassert_equal(out.fw_patch, 3);
	zassert_true(out.has_side);
	zassert_equal(out.side, 1);
	zassert_equal(out.side_source, 3);

	/* Truncated by the side bytes: the cluster tail still reads. */
	zassert_ok(remappr_hello_decode(buf, n - 2, &out));
	zassert_true(out.has_cluster);
	zassert_false(out.has_side);
	zassert_equal(out.side, 0xFF, "an absent side reads as unknown");

	/* A peer without the bits sends today's bytes and reads none. */
	in.caps = REMAPPR_NODE_CAP_SLIDERS;
	in.has_cluster = false;
	in.has_side = false;
	n = remappr_hello_encode(&in, buf, sizeof(buf));
	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 8 + 1);
	zassert_ok(remappr_hello_decode(buf, n, &out));
	zassert_false(out.has_cluster);
	zassert_equal(out.cluster_id, 0U);
	zassert_false(out.has_side);

	/* Side without cluster: the side bytes follow the slider tail. */
	in.caps = REMAPPR_NODE_CAP_SLIDERS | REMAPPR_NODE_CAP_SIDE;
	in.has_side = true;
	n = remappr_hello_encode(&in, buf, sizeof(buf));
	zassert_equal(n, REMAPPR_HELLO_WIRE_MIN + 8 + 1 + 2);
	zassert_ok(remappr_hello_decode(buf, n, &out));
	zassert_false(out.has_cluster);
	zassert_true(out.has_side);
	zassert_equal(out.side, 1);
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
