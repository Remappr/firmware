/*
 * RGB_SYNC wire codec (§7, M10): round-trip, golden byte layout (FROZEN),
 * unknown-effect rejection, fuzz.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/rgb.h>

#include <errno.h>
#include <string.h>

ZTEST_SUITE(rgb_sync, NULL, NULL, NULL, NULL, NULL);

ZTEST(rgb_sync, test_roundtrip)
{
	struct remappr_rgb_sync s = {
		.effect = REMAPPR_RGB_RAINBOW, .hue = 0x12, .sat = 0x34,
		.val = 0x56, .speed = 0x78, .epoch_ms = 0xDEADBEEFU,
	};
	struct remappr_rgb_sync got;
	uint8_t buf[REMAPPR_RGB_SYNC_LEN];

	zassert_equal(remappr_rgb_sync_encode(&s, buf), (int)REMAPPR_RGB_SYNC_LEN);
	zassert_equal(remappr_rgb_sync_decode(buf, &got), 0);
	zassert_equal(got.effect, s.effect);
	zassert_equal(got.hue, s.hue);
	zassert_equal(got.sat, s.sat);
	zassert_equal(got.val, s.val);
	zassert_equal(got.speed, s.speed);
	zassert_equal(got.epoch_ms, s.epoch_ms);
}

ZTEST(rgb_sync, test_golden_layout)
{
	/* FROZEN wire body — editing this array is a protocol break. */
	static const uint8_t golden[REMAPPR_RGB_SYNC_LEN] = {
		0x03,                   /* effect = RAINBOW */
		0x12, 0x34, 0x56, 0x78, /* hue, sat, val, speed */
		0xEF, 0xBE, 0xAD, 0xDE, /* epoch_ms LE = 0xDEADBEEF */
	};
	struct remappr_rgb_sync s = {
		.effect = REMAPPR_RGB_RAINBOW, .hue = 0x12, .sat = 0x34,
		.val = 0x56, .speed = 0x78, .epoch_ms = 0xDEADBEEFU,
	};
	uint8_t buf[REMAPPR_RGB_SYNC_LEN];

	zassert_equal(remappr_rgb_sync_encode(&s, buf), (int)REMAPPR_RGB_SYNC_LEN);
	zassert_mem_equal(buf, golden, sizeof(golden));
}

ZTEST(rgb_sync, test_decode_rejects_unknown_effect)
{
	uint8_t buf[REMAPPR_RGB_SYNC_LEN] = {0};
	struct remappr_rgb_sync s;

	buf[0] = REMAPPR_RGB_EFFECT_COUNT; /* one past the last valid id */
	zassert_equal(remappr_rgb_sync_decode(buf, &s), -EINVAL);

	buf[0] = 0xFF;
	zassert_equal(remappr_rgb_sync_decode(buf, &s), -EINVAL);
}

ZTEST(rgb_sync, test_null_args)
{
	uint8_t buf[REMAPPR_RGB_SYNC_LEN] = {0};
	struct remappr_rgb_sync s = {0};

	zassert_equal(remappr_rgb_sync_encode(NULL, buf), -EINVAL);
	zassert_equal(remappr_rgb_sync_encode(&s, NULL), -EINVAL);
	zassert_equal(remappr_rgb_sync_decode(NULL, &s), -EINVAL);
	zassert_equal(remappr_rgb_sync_decode(buf, NULL), -EINVAL);
}

ZTEST(rgb_sync, test_fuzz_valid_effects_roundtrip)
{
	/* Every valid effect id round-trips; render never reads out of range. */
	uint32_t rng = 0xA5A5F00DU;

	for (int i = 0; i < 20000; i++) {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;

		struct remappr_rgb_sync s = {
			.effect = (uint8_t)(rng % REMAPPR_RGB_EFFECT_COUNT),
			.hue = (uint8_t)rng,
			.sat = (uint8_t)(rng >> 8),
			.val = (uint8_t)(rng >> 16),
			.speed = (uint8_t)(rng >> 24),
			.epoch_ms = rng * 2654435761U,
		};
		uint8_t buf[REMAPPR_RGB_SYNC_LEN];
		struct remappr_rgb_sync got;

		zassert_equal(remappr_rgb_sync_encode(&s, buf),
			      (int)REMAPPR_RGB_SYNC_LEN);
		zassert_equal(remappr_rgb_sync_decode(buf, &got), 0);
		zassert_equal(got.epoch_ms, s.epoch_ms);

		uint16_t count = (uint16_t)((rng % 60U) + 1U);

		(void)remappr_rgb_render(&got, (uint16_t)(rng % count), count,
					 (uint32_t)(rng >> 3));
	}
}
