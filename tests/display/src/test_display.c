/*
 * DISPLAY_DATA wire codec (§7, M10c): round-trip, golden byte layout (FROZEN),
 * and the bounds checks (bad slot, text overrun, truncated header, small cap).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/display.h>

#include <errno.h>
#include <string.h>

ZTEST_SUITE(display_codec, NULL, NULL, NULL, NULL, NULL);

ZTEST(display_codec, test_roundtrip)
{
	struct remappr_display_data d = {
		.slot = 2, .flags = REMAPPR_DISPLAY_FLAG_INVERT, .len = 5,
	};
	struct remappr_display_data got;
	uint8_t buf[REMAPPR_DISPLAY_WIRE_MIN + REMAPPR_DISPLAY_TEXT_MAX];
	int n;

	memcpy(d.text, "Layer", 5);
	n = remappr_display_encode(&d, buf, sizeof(buf));
	zassert_equal(n, REMAPPR_DISPLAY_WIRE_MIN + 5, "encode len");
	zassert_equal(remappr_display_decode(buf, n, &got), 0, "decode");
	zassert_equal(got.slot, 2);
	zassert_equal(got.flags, REMAPPR_DISPLAY_FLAG_INVERT);
	zassert_equal(got.len, 5);
	zassert_mem_equal(got.text, "Layer", 5, "text");
}

ZTEST(display_codec, test_golden_layout)
{
	/* FROZEN wire body — editing this array is a protocol break. */
	static const uint8_t golden[] = {
		0x01,             /* slot = 1 */
		0x01,             /* flags = CLEAR */
		0x02,             /* len = 2 */
		'H', 'i',         /* text */
	};
	struct remappr_display_data d = {
		.slot = 1, .flags = REMAPPR_DISPLAY_FLAG_CLEAR, .len = 2,
	};
	uint8_t buf[16];
	int n;

	memcpy(d.text, "Hi", 2);
	n = remappr_display_encode(&d, buf, sizeof(buf));
	zassert_equal(n, (int)sizeof(golden), "encode len");
	zassert_mem_equal(buf, golden, sizeof(golden), "wire layout drift");
}

ZTEST(display_codec, test_empty_text)
{
	struct remappr_display_data d = {.slot = 0, .flags = 0, .len = 0};
	struct remappr_display_data got;
	uint8_t buf[8];
	int n = remappr_display_encode(&d, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_DISPLAY_WIRE_MIN, "header-only");
	zassert_equal(remappr_display_decode(buf, n, &got), 0, "decode empty");
	zassert_equal(got.len, 0);
}

ZTEST(display_codec, test_encode_rejects_bad_slot_and_len)
{
	struct remappr_display_data d = {.slot = REMAPPR_DISPLAY_SLOTS, .len = 0};
	uint8_t buf[64];

	zassert_equal(remappr_display_encode(&d, buf, sizeof(buf)), -EINVAL,
		      "bad slot must be rejected");

	d.slot = 0;
	d.len = REMAPPR_DISPLAY_TEXT_MAX + 1;
	zassert_equal(remappr_display_encode(&d, buf, sizeof(buf)), -EINVAL,
		      "oversize text must be rejected");
}

ZTEST(display_codec, test_encode_enospc)
{
	struct remappr_display_data d = {.slot = 0, .len = 10};
	uint8_t buf[5]; /* < 3 + 10 */

	zassert_equal(remappr_display_encode(&d, buf, sizeof(buf)), -ENOSPC,
		      "small dst must be rejected");
}

ZTEST(display_codec, test_decode_rejects_truncated_and_overrun)
{
	struct remappr_display_data got;
	uint8_t hdr[2] = {0, 0};
	uint8_t overrun[REMAPPR_DISPLAY_WIRE_MIN] = {0, 0, 5}; /* len=5, no text */
	uint8_t badslot[REMAPPR_DISPLAY_WIRE_MIN] = {REMAPPR_DISPLAY_SLOTS, 0, 0};

	zassert_equal(remappr_display_decode(hdr, sizeof(hdr), &got), -EINVAL,
		      "truncated header");
	zassert_equal(remappr_display_decode(overrun, sizeof(overrun), &got),
		      -EINVAL, "len overruns buffer");
	zassert_equal(remappr_display_decode(badslot, sizeof(badslot), &got),
		      -EINVAL, "bad slot");
}

ZTEST(display_codec, test_null_args)
{
	struct remappr_display_data d = {.slot = 0, .len = 0};
	uint8_t buf[8];

	zassert_equal(remappr_display_encode(NULL, buf, sizeof(buf)), -EINVAL);
	zassert_equal(remappr_display_encode(&d, NULL, sizeof(buf)), -EINVAL);
	zassert_equal(remappr_display_decode(NULL, 3, &d), -EINVAL);
	zassert_equal(remappr_display_decode(buf, 3, NULL), -EINVAL);
}
