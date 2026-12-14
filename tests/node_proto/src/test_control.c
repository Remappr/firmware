/*
 * node_proto CONTROL — 14-byte header serialization, full frame round-trip with
 * payload extremes (0 and 128 bytes), broadcast dst, and the framing/CRC/length
 * rejection paths (§12).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_proto.h>

ZTEST(node_proto_control, test_header_byte_layout)
{
	struct remappr_ctrl_header h = {
		.len = 0x0080,
		.type = REMAPPR_PKT_TIME_SYNC, /* 0x09 */
		.flags = 0xA5,
		.src = 0x1234,
		.dst = REMAPPR_CTRL_BROADCAST,
		.seq = 0x77,
		.hop_limit = 0x0B, /* only low nibble kept */
		.timestamp = 0xDEADBEEF,
	};
	uint8_t out[REMAPPR_CTRL_HEADER_LEN];

	zassert_equal(remappr_ctrl_header_encode(&h, out), REMAPPR_NP_OK);
	zassert_equal(out[0], 0x80); /* len LE */
	zassert_equal(out[1], 0x00);
	zassert_equal(out[2], 0x09);
	zassert_equal(out[3], 0xA5);
	zassert_equal(out[4], 0x34); /* src LE */
	zassert_equal(out[5], 0x12);
	zassert_equal(out[6], 0xFF); /* dst LE */
	zassert_equal(out[7], 0xFF);
	zassert_equal(out[8], 0x77);
	zassert_equal(out[9], 0x0B); /* hop_limit masked to 4 bits */
	zassert_equal(out[10], 0xEF); /* ts LE */
	zassert_equal(out[11], 0xBE);
	zassert_equal(out[12], 0xAD);
	zassert_equal(out[13], 0xDE);
}

ZTEST(node_proto_control, test_header_masks_hop_limit)
{
	struct remappr_ctrl_header h = {.len = 0, .hop_limit = 0xFF};
	uint8_t out[REMAPPR_CTRL_HEADER_LEN];
	struct remappr_ctrl_header back;

	zassert_equal(remappr_ctrl_header_encode(&h, out), REMAPPR_NP_OK);
	zassert_equal(remappr_ctrl_header_decode(out, &back), REMAPPR_NP_OK);
	zassert_equal(back.hop_limit, 0x0F, "hop_limit must clamp to 4 bits");
}

ZTEST(node_proto_control, test_header_rejects_oversized_len)
{
	struct remappr_ctrl_header h = {.len = REMAPPR_CTRL_MAX_PAYLOAD + 1};
	uint8_t out[REMAPPR_CTRL_HEADER_LEN];

	zassert_equal(remappr_ctrl_header_encode(&h, out), REMAPPR_NP_ETOOLONG);
}

static void frame_roundtrip(uint16_t plen)
{
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
	struct remappr_ctrl_header h = {
		.len = plen,
		.type = REMAPPR_PKT_CONFIG_SYNC,
		.flags = 0x01,
		.src = 0x0009,
		.dst = 0x0003,
		.seq = 0x21,
		.hop_limit = 4,
		.timestamp = 0x01020304,
	};
	struct remappr_ctrl_header out_h;
	const uint8_t *out_pl;
	int n;

	for (uint16_t i = 0; i < plen; i++) {
		payload[i] = (uint8_t)(i * 7 + 1);
	}

	n = remappr_ctrl_frame(&h, plen ? payload : NULL, frame, sizeof(frame));
	zassert_true(n > 0, "frame failed for plen %u: %d", plen, n);
	zassert_equal(frame[n - 1], REMAPPR_FRAME_DELIMITER);

	zassert_equal(remappr_ctrl_deframe(frame, n, scratch, sizeof(scratch),
					   &out_h, &out_pl),
		      REMAPPR_NP_OK);
	zassert_equal(out_h.len, plen);
	zassert_equal(out_h.type, h.type);
	zassert_equal(out_h.src, h.src);
	zassert_equal(out_h.dst, h.dst);
	zassert_equal(out_h.seq, h.seq);
	zassert_equal(out_h.hop_limit, h.hop_limit);
	zassert_equal(out_h.timestamp, h.timestamp);
	if (plen) {
		zassert_mem_equal(out_pl, payload, plen, "payload mismatch");
	} else {
		zassert_is_null(out_pl, "empty payload must be NULL");
	}
}

ZTEST(node_proto_control, test_frame_roundtrip_empty_payload)
{
	frame_roundtrip(0);
}

ZTEST(node_proto_control, test_frame_roundtrip_max_payload)
{
	frame_roundtrip(REMAPPR_CTRL_MAX_PAYLOAD);
}

ZTEST(node_proto_control, test_frame_roundtrip_mid_payload)
{
	frame_roundtrip(37);
}

ZTEST(node_proto_control, test_frame_rejects_oversized_payload)
{
	struct remappr_ctrl_header h = {.len = REMAPPR_CTRL_MAX_PAYLOAD + 1};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD + 1] = {0};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];

	zassert_equal(remappr_ctrl_frame(&h, payload, frame, sizeof(frame)),
		      REMAPPR_NP_ETOOLONG);
}

ZTEST(node_proto_control, test_deframe_detects_crc_corruption)
{
	uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
	struct remappr_ctrl_header h = {.len = 8, .type = REMAPPR_PKT_ACK,
				       .src = 1, .dst = 2};
	struct remappr_ctrl_header out_h;
	const uint8_t *out_pl;
	int n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));

	frame[3] ^= 0x80; /* flip a bit inside the framed record */
	zassert_equal(remappr_ctrl_deframe(frame, n, scratch, sizeof(scratch),
					   &out_h, &out_pl),
		      REMAPPR_NP_ECRC);
}

ZTEST(node_proto_control, test_deframe_rejects_truncated)
{
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
	struct remappr_ctrl_header h = {.len = 0, .type = REMAPPR_PKT_HEARTBEAT};
	struct remappr_ctrl_header out_h;
	const uint8_t *out_pl;
	int n = remappr_ctrl_frame(&h, NULL, frame, sizeof(frame));

	/* A frame cut short of its CRC trailer must fail (the exact error depends
	 * on where the cut lands in the COBS structure — any negative is correct). */
	for (int cut = 1; cut < n - 1; cut++) {
		int rc = remappr_ctrl_deframe(frame, cut, scratch, sizeof(scratch),
					      &out_h, &out_pl);
		zassert_true(rc < 0, "truncation to %d decoded OK", cut);
	}
}

/* The record-level parser (used by a receiver that already COBS-decoded the
 * frame to classify it) accepts exactly what deframe accepts. */
ZTEST(node_proto_control, test_parse_record_matches_deframe)
{
	const uint8_t pl[3] = {0x11, 0x00, 0x22};
	struct remappr_ctrl_header h = {
		.len = sizeof(pl), .type = REMAPPR_PKT_HEARTBEAT, .src = 7,
		.dst = REMAPPR_CTRL_BROADCAST, .hop_limit = 4,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	uint8_t rec[REMAPPR_CTRL_RECORD_MAX];
	struct remappr_ctrl_header out_h;
	const uint8_t *out_pl;
	int n = remappr_ctrl_frame(&h, pl, frame, sizeof(frame));

	zassert_true(n > 0);
	/* Strip the delimiter and decode once, as the node_bus receiver does. */
	int dl = remappr_cobs_decode(frame, (size_t)n - 1, rec, sizeof(rec));

	zassert_equal(dl, REMAPPR_CTRL_HEADER_LEN + (int)sizeof(pl) + 2);
	zassert_equal(remappr_ctrl_parse_record(rec, (size_t)dl, &out_h, &out_pl),
		      REMAPPR_NP_OK);
	zassert_equal(out_h.type, REMAPPR_PKT_HEARTBEAT);
	zassert_equal(out_h.len, sizeof(pl));
	zassert_mem_equal(out_pl, pl, sizeof(pl));
	zassert_true(out_pl >= rec && out_pl < rec + dl, "payload points into rec");

	/* Short, length-mismatched and CRC-corrupt records are rejected. */
	zassert_equal(remappr_ctrl_parse_record(rec, REMAPPR_CTRL_HEADER_LEN + 1,
						&out_h, &out_pl),
		      REMAPPR_NP_ETOOSHORT);
	zassert_equal(remappr_ctrl_parse_record(rec, (size_t)dl - 1, &out_h, &out_pl),
		      REMAPPR_NP_EBADFRAME);
	rec[REMAPPR_CTRL_HEADER_LEN] ^= 0x01U;
	zassert_equal(remappr_ctrl_parse_record(rec, (size_t)dl, &out_h, &out_pl),
		      REMAPPR_NP_ECRC);
	zassert_equal(remappr_ctrl_parse_record(NULL, (size_t)dl, &out_h, &out_pl),
		      REMAPPR_NP_EINVAL);
}

ZTEST_SUITE(node_proto_control, NULL, NULL, NULL, NULL, NULL);
