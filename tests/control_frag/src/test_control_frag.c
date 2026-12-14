/*
 * RUCP §9.2 universal-response fragmentation (emit side) — unit tests.
 *
 * Drives remappr_control_frag_send() through a capture sink and checks: a reply
 * that fits one frame goes out verbatim; an oversized [0xE2][UCH][inner] reply
 * splits into a FRAG chain whose flags (RESP always, FRAG_FIRST on the first,
 * FRAG_MORE on every fragment but the last) and cloned UCH are correct and whose
 * post-UCH bytes reassemble to the original inner stream; oversized non-universal
 * input is rejected; malformed input and send failures are reported.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/control_frag.h>
#include <remappr/control.h>

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#define FRAME_CAP REMAPPR_CONTROL_FRAME_CAP /* 64 */
#define HDR	  (1U + REMAPPR_UCH_LEN)    /* transport tag + UCH = 9 */
#define CHUNK	  (FRAME_CAP - HDR)	    /* 55 inner bytes per frame */

/* Capture sink — record every emitted frame. */
#define MAX_FRAMES 16
static uint8_t cap_buf[MAX_FRAMES][REMAPPR_CONTROL_FRAME_CAP];
static size_t cap_len[MAX_FRAMES];
static int cap_n;
static int cap_fail_at; /* 1-based frame index to fail at; 0 = never */

static void cap_reset(void)
{
	cap_n = 0;
	cap_fail_at = 0;
	memset(cap_buf, 0, sizeof(cap_buf));
	memset(cap_len, 0, sizeof(cap_len));
}

static int cap_send(const uint8_t *frame, size_t len)
{
	zassert_true(cap_n < MAX_FRAMES, "too many frames");
	zassert_true(len <= REMAPPR_CONTROL_FRAME_CAP, "frame exceeds cap");
	memcpy(cap_buf[cap_n], frame, len);
	cap_len[cap_n] = len;
	cap_n++;
	if (cap_fail_at != 0 && cap_n == cap_fail_at) {
		return -5;
	}
	return 0;
}

/* Build [0xE2][UCH][inner: bytes 0,1,2,...]. UCH: v2, ns 0x07, flags RESP,
 * request_id 0x42, target 0x0009, reserved 0. Returns the total framed length. */
static size_t build_universal(uint8_t *out, size_t inner_len)
{
	out[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	out[1] = REMAPPR_UCH_VERSION;
	out[2] = 0x07;
	out[3] = REMAPPR_UCH_FLAG_RESP;
	out[4] = 0x42;
	out[5] = 0x09;
	out[6] = 0x00;
	out[7] = 0x00;
	out[8] = 0x00;
	for (size_t i = 0; i < inner_len; i++) {
		out[HDR + i] = (uint8_t)(i & 0xFF);
	}
	return HDR + inner_len;
}

ZTEST_SUITE(control_frag, NULL, NULL, NULL, NULL, NULL);

/* A reply that fits one frame is sent verbatim with no FRAG flags set. */
ZTEST(control_frag, test_fits_one_frame)
{
	uint8_t full[REMAPPR_CONTROL_FRAME_CAP];
	size_t len = build_universal(full, CHUNK); /* exactly one frame */

	cap_reset();
	zassert_equal(remappr_control_frag_send(full, len, FRAME_CAP, cap_send), 0);
	zassert_equal(cap_n, 1, "single frame");
	zassert_equal(cap_len[0], len);
	zassert_mem_equal(cap_buf[0], full, len, "verbatim");
	zassert_equal(cap_buf[0][3] & (REMAPPR_UCH_FLAG_FRAG_FIRST |
				       REMAPPR_UCH_FLAG_FRAG_MORE),
		      0, "no FRAG flags when it fits");
	zassert_equal(cap_buf[0][7], 0, "no frag_index on a single frame");
	zassert_equal(cap_buf[0][8], 0, "no frag_count on a single frame");
}

/* An oversized reply splits into a FRAG chain; flags + UCH are correct and the
 * post-UCH bytes reassemble to the original inner stream (§9.2). */
ZTEST(control_frag, test_fragments_and_reassembles)
{
	uint8_t full[256];
	size_t inner_len = 150; /* 3 frames: 55 + 55 + 40 */
	size_t len = build_universal(full, inner_len);

	cap_reset();
	zassert_equal(remappr_control_frag_send(full, len, FRAME_CAP, cap_send), 0);
	zassert_equal(cap_n, 3, "ceil(150/55) == 3 frames");

	uint8_t reasm[256];
	size_t off = 0;

	for (int f = 0; f < cap_n; f++) {
		const uint8_t *fr = cap_buf[f];
		bool first = (f == 0);
		bool last = (f == cap_n - 1);
		uint8_t fl = fr[3];

		/* Tag + UCH cloned, identical except the flags byte. */
		zassert_equal(fr[0], REMAPPR_CONTROL_UNIVERSAL_TAG);
		zassert_equal(fr[1], REMAPPR_UCH_VERSION);
		zassert_equal(fr[2], 0x07, "ns preserved");
		zassert_equal(fr[4], 0x42, "request_id preserved");
		zassert_equal(fr[5], 0x09, "target lo preserved");
		zassert_equal(fr[6], 0x00, "target hi preserved");

		zassert_true(fl & REMAPPR_UCH_FLAG_RESP, "RESP on every fragment");
		zassert_equal(!!(fl & REMAPPR_UCH_FLAG_FRAG_FIRST), first,
			      "FRAG_FIRST only on the first");
		zassert_equal(!!(fl & REMAPPR_UCH_FLAG_FRAG_MORE), !last,
			      "FRAG_MORE on all but the last");
		zassert_equal(fr[7], (uint8_t)f, "frag_index == frame number");
		zassert_equal(fr[8], (uint8_t)cap_n, "frag_count == total frames");
		zassert_true(cap_len[f] <= FRAME_CAP, "frame within cap");

		memcpy(&reasm[off], &fr[HDR], cap_len[f] - HDR);
		off += cap_len[f] - HDR;
	}
	zassert_equal(off, inner_len, "reassembled length == original inner");
	zassert_mem_equal(reasm, &full[HDR], inner_len, "inner round-trips");
}

/* Every fragment carries its 0-based index (UCH off 6) + the total count
 * (off 7) in the reserved u16, so a receiver can spot a dropped middle frame. */
ZTEST(control_frag, test_frag_sequence_stamped)
{
	uint8_t full[512];
	size_t inner_len = 200; /* ceil(200 / 55) = 4 frames */
	size_t len = build_universal(full, inner_len);

	cap_reset();
	zassert_equal(remappr_control_frag_send(full, len, FRAME_CAP, cap_send), 0);
	zassert_equal(cap_n, 4, "ceil(200/55) == 4 frames");

	for (int f = 0; f < cap_n; f++) {
		zassert_equal(cap_buf[f][7], (uint8_t)f,
			      "frag_index is the 0-based frame number");
		zassert_equal(cap_buf[f][8], (uint8_t)cap_n,
			      "frag_count is the total on every fragment");
	}
}

/* One byte over a frame -> two frames (full, then a single byte). */
ZTEST(control_frag, test_one_over_boundary)
{
	uint8_t full[256];
	size_t len = build_universal(full, CHUNK + 1);

	cap_reset();
	zassert_equal(remappr_control_frag_send(full, len, FRAME_CAP, cap_send), 0);
	zassert_equal(cap_n, 2, "two frames");
	zassert_equal(cap_len[0], FRAME_CAP, "first frame full");
	zassert_equal(cap_len[1], HDR + 1, "second carries one byte");
	zassert_true(cap_buf[1][3] & REMAPPR_UCH_FLAG_RESP, NULL);
	zassert_false(cap_buf[1][3] & REMAPPR_UCH_FLAG_FRAG_MORE,
		      "last fragment clears MORE");
}

/* A non-universal buffer larger than one frame is rejected, never mis-split. */
ZTEST(control_frag, test_non_universal_oversized_rejected)
{
	uint8_t full[128];

	memset(full, 0xAB, sizeof(full));
	full[0] = 0x01; /* legacy response tag, not 0xE2 */

	cap_reset();
	zassert_equal(remappr_control_frag_send(full, 100, FRAME_CAP, cap_send),
		      -EMSGSIZE);
	zassert_equal(cap_n, 0, "nothing emitted");
}

/* Genuinely malformed inputs are rejected without emitting. */
ZTEST(control_frag, test_malformed)
{
	uint8_t full[64];
	size_t len = build_universal(full, 4);

	cap_reset();
	zassert_equal(remappr_control_frag_send(NULL, len, FRAME_CAP, cap_send),
		      -EINVAL, "NULL buffer");
	zassert_equal(remappr_control_frag_send(full, len, FRAME_CAP, NULL),
		      -EINVAL, "NULL send");
	zassert_equal(remappr_control_frag_send(full, 0, FRAME_CAP, cap_send),
		      -EINVAL, "zero length");
	zassert_equal(remappr_control_frag_send(full, len, 0, cap_send),
		      -EINVAL, "zero frame cap");
	zassert_equal(cap_n, 0);
}

/* A reply shorter than the frag header still fits one frame and goes out
 * verbatim. The §19 FINISH ack is a 6-byte status-only legacy reply (RESP_HDR,
 * no data), well under FRAG_HDR_LEN; routing it through frag_send must not
 * reject it. Regression guard for the FINISH "no reply"/-EINVAL bug. */
ZTEST(control_frag, test_short_reply_below_header_fits)
{
	uint8_t reply[REMAPPR_CONTROL_RESP_HDR_LEN] = {
		0x61, 0x01, 0x00, 0x00, 0x00, 0x00, /* AFINISH ack: cmd, seq, OK, _, dlen=0 */
	};

	zassert_true(sizeof(reply) < HDR, "precondition: shorter than the frag header");

	cap_reset();
	zassert_equal(remappr_control_frag_send(reply, sizeof(reply), FRAME_CAP,
						cap_send), 0);
	zassert_equal(cap_n, 1, "single frame");
	zassert_equal(cap_len[0], sizeof(reply), "verbatim length");
	zassert_mem_equal(cap_buf[0], reply, sizeof(reply), "verbatim bytes");
}

/* An oversized universal reply whose frame cap cannot hold the per-fragment
 * header is rejected as -EMSGSIZE (it is well-formed, just unsplittable here) —
 * not -EINVAL, and never with a zero-size chunk loop. */
ZTEST(control_frag, test_oversized_tiny_cap_rejected)
{
	uint8_t full[64];
	size_t len = build_universal(full, 4); /* HDR + 4 = 13, > HDR */

	cap_reset();
	zassert_equal(remappr_control_frag_send(full, len, HDR, cap_send),
		      -EMSGSIZE);
	zassert_equal(cap_n, 0, "nothing emitted");
}

/* A failing send short-circuits the chain and returns its error. */
ZTEST(control_frag, test_send_failure_propagates)
{
	uint8_t full[256];
	size_t len = build_universal(full, 150); /* would be 3 frames */

	cap_reset();
	cap_fail_at = 2; /* fail on the 2nd send */
	zassert_equal(remappr_control_frag_send(full, len, FRAME_CAP, cap_send), -5);
	zassert_equal(cap_n, 2, "stopped after the failing send");
}
