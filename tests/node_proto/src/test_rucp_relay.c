// pattern-check: skip — ztest fixtures for the RUCP relay payload codec.
/*
 * §7.3 RUCP relay payload: golden bytes, round trip and the bounds.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/node_proto.h>

ZTEST_SUITE(rucp_relay, NULL, NULL, NULL, NULL, NULL);

ZTEST(rucp_relay, test_golden_roundtrip)
{
	const uint8_t frame[] = {0xE2, 0x02, 0x0C, 0x00, 0x07};
	const struct remappr_rucp_relay r = {
		.target = 0x0102, .origin = 0x0003, .kind = REMAPPR_RUCP_RELAY_REPLY,
		.frame = frame, .frame_len = sizeof(frame),
	};
	const uint8_t golden[] = {0x02, 0x01, 0x03, 0x00, 0x01, 0xE2, 0x02, 0x0C, 0x00, 0x07};
	uint8_t out[REMAPPR_CTRL_MAX_PAYLOAD];
	struct remappr_rucp_relay back;

	zassert_equal(remappr_rucp_relay_encode(&r, out, sizeof(out)), sizeof(golden));
	zassert_mem_equal(out, golden, sizeof(golden));
	zassert_ok(remappr_rucp_relay_decode(out, sizeof(golden), &back));
	zassert_equal(back.target, 0x0102);
	zassert_equal(back.origin, 3);
	zassert_equal(back.kind, REMAPPR_RUCP_RELAY_REPLY);
	zassert_equal(back.frame_len, sizeof(frame));
	zassert_mem_equal(back.frame, frame, sizeof(frame));
}

ZTEST(rucp_relay, test_bounds)
{
	uint8_t big[REMAPPR_RUCP_RELAY_FRAME_MAX + 1] = {0xE2};
	struct remappr_rucp_relay r = {.kind = REMAPPR_RUCP_RELAY_REQ, .frame = big,
				       .frame_len = REMAPPR_RUCP_RELAY_FRAME_MAX};
	uint8_t out[REMAPPR_CTRL_MAX_PAYLOAD];
	struct remappr_rucp_relay back;

	/* A full 64-byte frame fits one CONTROL payload. */
	zassert_equal(remappr_rucp_relay_encode(&r, out, sizeof(out)),
		      REMAPPR_RUCP_RELAY_HDR_LEN + REMAPPR_RUCP_RELAY_FRAME_MAX);
	zassert_equal(remappr_rucp_relay_encode(&r, out, 10), REMAPPR_NP_ENOSPC);
	r.kind = 2;
	zassert_equal(remappr_rucp_relay_encode(&r, out, sizeof(out)), REMAPPR_NP_EINVAL,
		      "unknown kind");
	r.kind = REMAPPR_RUCP_RELAY_REQ;
	r.frame_len = 0;
	zassert_equal(remappr_rucp_relay_encode(&r, out, sizeof(out)), REMAPPR_NP_EINVAL,
		      "empty frame");

	/* Decode: a header alone, an oversize frame, an unknown kind. */
	zassert_equal(remappr_rucp_relay_decode(out, REMAPPR_RUCP_RELAY_HDR_LEN, &back),
		      REMAPPR_NP_ETOOSHORT);
	zassert_equal(remappr_rucp_relay_decode(out, REMAPPR_RUCP_RELAY_HDR_LEN +
						REMAPPR_RUCP_RELAY_FRAME_MAX + 1, &back),
		      REMAPPR_NP_EINVAL);
	out[4] = 9;
	zassert_equal(remappr_rucp_relay_decode(out, 8, &back), REMAPPR_NP_EINVAL);
}
