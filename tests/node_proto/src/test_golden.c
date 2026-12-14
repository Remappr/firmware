/*
 * node_proto golden frames — freeze the on-wire ABI (§35). The encoder must
 * reproduce the recorded bytes for fixed inputs, and the decoder must recover
 * the original fields from them. A diff here is an intentional wire break.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/node_proto.h>

#include "golden_frames.h"

ZTEST(node_proto_golden, test_input_event_frame_matches_golden)
{
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY,
		.pressed = true,
		.seq = 5,
		.src = 0x11,
		.input_id = 0x0207,
		.timestamp = 0x1234,
	};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	int n = remappr_input_event_frame(&ev, frame, sizeof(frame));

	zassert_equal(n, GOLDEN_IE_FRAME_LEN, "frame len %d", n);
	zassert_mem_equal(frame, golden_input_event_frame, n,
			  "INPUT_EVENT wire bytes drifted");
}

ZTEST(node_proto_golden, test_input_event_deframe_golden)
{
	struct remappr_input_event ev;

	zassert_equal(remappr_input_event_deframe(golden_input_event_frame,
						  GOLDEN_IE_FRAME_LEN, &ev),
		      REMAPPR_NP_OK);
	zassert_equal(ev.kind, REMAPPR_INPUT_KEY);
	zassert_true(ev.pressed);
	zassert_equal(ev.seq, 5);
	zassert_equal(ev.src, 0x11);
	zassert_equal(ev.input_id, 0x0207);
	zassert_equal(ev.timestamp, 0x1234);
}

ZTEST(node_proto_golden, test_ctrl_frame_matches_golden)
{
	struct remappr_ctrl_header h = {
		.len = 4,
		.type = REMAPPR_PKT_HELLO,
		.flags = 0x00,
		.src = 0x0001,
		.dst = REMAPPR_CTRL_BROADCAST,
		.seq = 7,
		.hop_limit = 3,
		.timestamp = 0xDEADBEEF,
	};
	uint8_t payload[4] = {0xAA, 0xBB, 0xCC, 0xDD};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));

	zassert_equal(n, GOLDEN_CTRL_FRAME_LEN, "frame len %d", n);
	zassert_mem_equal(frame, golden_ctrl_frame, n,
			  "CONTROL wire bytes drifted");
}

ZTEST(node_proto_golden, test_ctrl_deframe_golden)
{
	uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
	struct remappr_ctrl_header h;
	const uint8_t *pl;
	uint8_t expect[4] = {0xAA, 0xBB, 0xCC, 0xDD};

	zassert_equal(remappr_ctrl_deframe(golden_ctrl_frame, GOLDEN_CTRL_FRAME_LEN,
					   scratch, sizeof(scratch), &h, &pl),
		      REMAPPR_NP_OK);
	zassert_equal(h.len, 4);
	zassert_equal(h.type, REMAPPR_PKT_HELLO);
	zassert_equal(h.src, 0x0001);
	zassert_equal(h.dst, REMAPPR_CTRL_BROADCAST);
	zassert_equal(h.seq, 7);
	zassert_equal(h.hop_limit, 3);
	zassert_equal(h.timestamp, 0xDEADBEEF);
	zassert_mem_equal(pl, expect, 4, "payload drifted");
}

ZTEST_SUITE(node_proto_golden, NULL, NULL, NULL, NULL, NULL);
