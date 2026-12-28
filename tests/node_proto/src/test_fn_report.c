/*
 * §9.2 function report payload: golden bytes, round trip and the bounds.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/function.h>
#include <remappr/joystick.h>
#include <remappr/node_proto.h>

/* The packet carries the joystick's report as it is, named by its function bit. */
BUILD_ASSERT(REMAPPR_FN_REPORT_GAMEPAD_LEN == REMAPPR_JOY_REPORT_LEN);
BUILD_ASSERT(BIT(REMAPPR_FN_REPORT_GAMEPAD) == REMAPPR_FN_GAMEPAD);

ZTEST_SUITE(fn_report, NULL, NULL, NULL, NULL, NULL);

/* Buttons 1 and 32, hat right, X = 0x1234, Rz = -2. */
static const uint8_t pad[REMAPPR_FN_REPORT_GAMEPAD_LEN] = {
	0x01, 0x00, 0x00, 0x80, 0x02, 0x34, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0xFE, 0xFF,
};

ZTEST(fn_report, test_golden_roundtrip)
{
	const struct remappr_fn_report r = {
		.fn = REMAPPR_FN_REPORT_GAMEPAD, .seq = 0x5A, .len = sizeof(pad), .data = pad,
	};
	const uint8_t golden[] = {0x04, 0x00, 0x5A, 0x01, 0x00, 0x00, 0x80, 0x02, 0x34, 0x12,
				  0,    0,    0,    0,    0,    0,    0,    0,    0xFE, 0xFF};
	uint8_t out[REMAPPR_FN_REPORT_WIRE_MAX];
	struct remappr_fn_report back;

	zassert_equal(sizeof(golden), REMAPPR_FN_REPORT_WIRE_MAX);
	zassert_equal(remappr_fn_report_encode(&r, out, sizeof(out)), sizeof(golden));
	zassert_mem_equal(out, golden, sizeof(golden));
	zassert_ok(remappr_fn_report_decode(golden, sizeof(golden), &back));
	zassert_equal(back.fn, REMAPPR_FN_REPORT_GAMEPAD);
	zassert_equal(back.instance, 0);
	zassert_equal(back.seq, 0x5A);
	zassert_equal(back.len, sizeof(pad));
	zassert_mem_equal(back.data, pad, sizeof(pad));
}

/* Whatever a peer sends: every length, and every function and instance number. */
ZTEST(fn_report, test_decode_refuses_what_it_does_not_know)
{
	uint8_t in[REMAPPR_CTRL_MAX_PAYLOAD] = {REMAPPR_FN_REPORT_GAMEPAD};
	struct remappr_fn_report r;

	for (size_t len = 0; len <= sizeof(in); len++) {
		const int rc = remappr_fn_report_decode(in, len, &r);

		if (len == REMAPPR_FN_REPORT_WIRE_MAX) {
			zassert_ok(rc);
		} else {
			zassert_equal(rc, (len <= REMAPPR_FN_REPORT_HDR_LEN) ? REMAPPR_NP_ETOOSHORT
									    : REMAPPR_NP_EINVAL,
				      "length %zu gave %d", len, rc);
		}
	}
	for (int v = 0; v <= UINT8_MAX; v++) {
		in[0] = (uint8_t)v;
		in[1] = 0U;
		zassert_equal(remappr_fn_report_decode(in, REMAPPR_FN_REPORT_WIRE_MAX, &r) == 0,
			      v == REMAPPR_FN_REPORT_GAMEPAD, "function %d", v);
		in[0] = REMAPPR_FN_REPORT_GAMEPAD;
		in[1] = (uint8_t)v;
		zassert_equal(remappr_fn_report_decode(in, REMAPPR_FN_REPORT_WIRE_MAX, &r) == 0,
			      v == 0, "instance %d", v);
	}
	zassert_equal(remappr_fn_report_decode(NULL, 20, &r), REMAPPR_NP_EINVAL);
}

ZTEST(fn_report, test_encode_bounds)
{
	struct remappr_fn_report r = {
		.fn = REMAPPR_FN_REPORT_GAMEPAD, .len = sizeof(pad), .data = pad,
	};
	uint8_t out[REMAPPR_FN_REPORT_WIRE_MAX];

	zassert_equal(remappr_fn_report_encode(&r, out, sizeof(out) - 1U), REMAPPR_NP_ENOSPC);
	r.len--;
	zassert_equal(remappr_fn_report_encode(&r, out, sizeof(out)), REMAPPR_NP_EINVAL);
	r.len++;
	r.instance = 1;
	zassert_equal(remappr_fn_report_encode(&r, out, sizeof(out)), REMAPPR_NP_EINVAL);
	r.instance = 0;
	r.fn = 3;
	zassert_equal(remappr_fn_report_encode(&r, out, sizeof(out)), REMAPPR_NP_EINVAL);
	r.fn = REMAPPR_FN_REPORT_GAMEPAD;
	r.data = NULL;
	zassert_equal(remappr_fn_report_encode(&r, out, sizeof(out)), REMAPPR_NP_EINVAL);
}

/* At rest as the joystick encodes it, and not with any single byte changed. */
ZTEST(fn_report, test_at_rest)
{
	const struct remappr_joy_report none = {.hat = REMAPPR_JOY_HAT_CENTRED};
	uint8_t data[REMAPPR_JOY_REPORT_LEN];

	remappr_joy_report_encode(&none, data);
	zassert_true(remappr_fn_report_gamepad_at_rest(data));
	for (size_t i = 0; i < sizeof(data); i++) {
		data[i] ^= 1U;
		zassert_false(remappr_fn_report_gamepad_at_rest(data), "byte %zu", i);
		data[i] ^= 1U;
	}
}
