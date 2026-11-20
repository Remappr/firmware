/*
 * node_proto INPUT_EVENT — byte-exact serialization, the byte-0 bit packing,
 * full frame round-trip, and CRC / framing rejection paths (§12).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/node_proto.h>

static void expect_eq(const struct remappr_input_event *a,
		      const struct remappr_input_event *b)
{
	zassert_equal(a->kind, b->kind);
	zassert_equal(a->pressed, b->pressed);
	zassert_equal(a->seq, b->seq);
	zassert_equal(a->src, b->src);
	zassert_equal(a->input_id, b->input_id);
	zassert_equal(a->timestamp, b->timestamp);
}

ZTEST(node_proto_input_event, test_byte_layout)
{
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_ENCODER, /* 0x1 */
		.pressed = true,
		.seq = 0x5,
		.src = 0x11,
		.input_id = 0x0207,
		.timestamp = 0x1234,
	};
	uint8_t out[REMAPPR_INPUT_EVENT_LEN];

	zassert_equal(remappr_input_event_encode(&ev, out), REMAPPR_NP_OK);
	/* byte0 = kind[7:4] | press[3] | seq[2:0] = 0x10 | 0x08 | 0x05 = 0x1D */
	zassert_equal(out[0], 0x1D, "byte0 packing");
	zassert_equal(out[1], 0x11);
	zassert_equal(out[2], 0x07); /* input_id LE low */
	zassert_equal(out[3], 0x02); /* input_id LE high */
	zassert_equal(out[4], 0x34); /* ts LE low */
	zassert_equal(out[5], 0x12); /* ts LE high */
}

/* A slider move (slider cluster proposal A1): kind 0x5, the position in
 * input_id's high byte and the follower's slider rank in its low byte. */
ZTEST(node_proto_input_event, test_slider_layout)
{
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_SLIDER,
		.seq = 0x2,
		.src = 0x07,
		.input_id = (0xC8 << 8) | 0x01, /* position 200, slider 1 */
		.timestamp = 0x0010,
	};
	struct remappr_input_event back;
	uint8_t out[REMAPPR_INPUT_EVENT_LEN];

	zassert_equal(REMAPPR_INPUT_SLIDER, 0x5, "frozen wire value");
	zassert_equal(remappr_input_event_encode(&ev, out), REMAPPR_NP_OK);
	zassert_equal(out[0], 0x52, "kind 5, not pressed, seq 2");
	zassert_equal(out[2], 0x01, "slider rank");
	zassert_equal(out[3], 0xC8, "position");
	zassert_equal(remappr_input_event_decode(out, &back), REMAPPR_NP_OK);
	expect_eq(&ev, &back);
}

ZTEST(node_proto_input_event, test_encode_decode_roundtrip)
{
	for (uint8_t kind = 0; kind <= 0x0F; kind++) {
		for (uint8_t seq = 0; seq <= 0x07; seq++) {
			struct remappr_input_event in = {
				.kind = kind,
				.pressed = (seq & 1),
				.seq = seq,
				.src = (uint8_t)(0xA0 ^ kind),
				.input_id = (uint16_t)(0x1000 + kind * 16 + seq),
				.timestamp = (uint16_t)(seq << 12 | kind),
			};
			uint8_t wire[REMAPPR_INPUT_EVENT_LEN];
			struct remappr_input_event out;

			zassert_equal(remappr_input_event_encode(&in, wire),
				      REMAPPR_NP_OK);
			zassert_equal(remappr_input_event_decode(wire, &out),
				      REMAPPR_NP_OK);
			expect_eq(&in, &out);
		}
	}
}

ZTEST(node_proto_input_event, test_encode_rejects_overflow_fields)
{
	struct remappr_input_event ev = {0};
	uint8_t out[REMAPPR_INPUT_EVENT_LEN];

	ev.kind = 0x10; /* > 4 bits */
	zassert_equal(remappr_input_event_encode(&ev, out), REMAPPR_NP_EINVAL);

	ev.kind = 0x0;
	ev.seq = 0x08; /* > 3 bits */
	zassert_equal(remappr_input_event_encode(&ev, out), REMAPPR_NP_EINVAL);
}

ZTEST(node_proto_input_event, test_frame_deframe_roundtrip)
{
	struct remappr_input_event in = {
		.kind = REMAPPR_INPUT_KEY,
		.pressed = true,
		.seq = 3,
		.src = 0x42,
		.input_id = 0xBEEF,
		.timestamp = 0xCAFE,
	};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	struct remappr_input_event out;
	int n;

	n = remappr_input_event_frame(&in, frame, sizeof(frame));
	zassert_true(n > 0, "frame failed: %d", n);
	zassert_equal(frame[n - 1], REMAPPR_FRAME_DELIMITER, "missing delimiter");

	zassert_equal(remappr_input_event_deframe(frame, n, &out), REMAPPR_NP_OK);
	expect_eq(&in, &out);

	/* Deframing without the trailing delimiter must also work. */
	zassert_equal(remappr_input_event_deframe(frame, n - 1, &out),
		      REMAPPR_NP_OK);
	expect_eq(&in, &out);
}

ZTEST(node_proto_input_event, test_deframe_detects_crc_corruption)
{
	struct remappr_input_event in = {.kind = 0, .pressed = true, .seq = 1,
					 .src = 1, .input_id = 2, .timestamp = 3};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	struct remappr_input_event out;
	int n = remappr_input_event_frame(&in, frame, sizeof(frame));

	/* Flip a payload bit inside the COBS body (index 1 is the first data byte). */
	frame[1] ^= 0x01;
	zassert_equal(remappr_input_event_deframe(frame, n, &out),
		      REMAPPR_NP_ECRC);
}

ZTEST(node_proto_input_event, test_frame_enospc)
{
	struct remappr_input_event in = {0};
	uint8_t small[4];

	zassert_equal(remappr_input_event_frame(&in, small, sizeof(small)),
		      REMAPPR_NP_ENOSPC);
}

/* §N4c coordinator timestamp-consume (remappr_input_event_age_us): interpret a
 * follower's 16-bit / 16 µs root-clock stamp as an age the coordinator subtracts
 * from its own clock. */
ZTEST(node_proto_input_event, test_age_us_unstamped_is_zero)
{
	/* ts16 == 0 means the follower did not stamp (mode-B / pre-sync). */
	zassert_equal(remappr_input_event_age_us(0, 12345U), 0U);
}

ZTEST(node_proto_input_event, test_age_us_basic)
{
	/* root now 16000 µs -> 1000 ticks of 16 µs. A stamp 50 ticks earlier (950)
	 * is 50 * 16 = 800 µs old; the same instant is zero age. */
	zassert_equal(remappr_input_event_age_us(950, 16000U), 800U);
	zassert_equal(remappr_input_event_age_us(1000, 16000U), 0U);
}

ZTEST(node_proto_input_event, test_age_us_sub_ms)
{
	/* Aged against the µs clock, not a floored ms: a stamp 800 µs old inside
	 * one millisecond reads 800, where a 16 ms "now" read it as 0. */
	zassert_equal(remappr_input_event_age_us(1000, 16800U), 800U);
}

ZTEST(node_proto_input_event, test_age_us_wraps_across_16bit_boundary)
{
	/* now = 1000 ticks, stamp = 65500: the naive 1000 - 65500 is negative, but
	 * the unsigned 16-bit delta is 1036 ticks — the stamp is ~16.5 ms in the
	 * past, across one counter wrap — i.e. 1036 * 16 = 16576 µs. */
	zassert_equal(remappr_input_event_age_us(65500, 16000U), 16576U);
}

ZTEST(node_proto_input_event, test_age_us_stamp_ahead_is_zero)
{
	/* now = 1000 ticks, but time sync carries some error: a stamp 0.4 ms
	 * "after" now (1025) is a brand-new event, not one 65511 ticks (~1.05 s)
	 * old. */
	zassert_equal(remappr_input_event_age_us(1025, 16000U), 0U);
	/* The far edge of the lower half is still a real age. */
	zassert_equal(remappr_input_event_age_us((uint16_t)(1000U - 0x7FFFU), 16000U),
		      0x7FFFU * 16U);
	zassert_equal(remappr_input_event_age_us((uint16_t)(1000U - 0x8000U), 16000U), 0U);
}

ZTEST_SUITE(node_proto_input_event, NULL, NULL, NULL, NULL, NULL);
