/*
 * Haptic pattern engine + HAPTIC_TRIGGER codec (§7, M10d): codec round-trip,
 * golden byte layout (FROZEN), unknown-effect rejection, and the amplitude
 * envelope shape of each effect.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/haptic.h>

#include <errno.h>

/* ---- codec --------------------------------------------------------------- */

ZTEST_SUITE(haptic_codec, NULL, NULL, NULL, NULL, NULL);

ZTEST(haptic_codec, test_roundtrip)
{
	struct remappr_haptic_trigger t = {
		.effect = REMAPPR_HAPTIC_RAMP, .intensity = 0xAB,
		.duration_ms = 0x1234,
	};
	struct remappr_haptic_trigger got;
	uint8_t buf[REMAPPR_HAPTIC_TRIGGER_LEN];

	zassert_equal(remappr_haptic_encode(&t, buf),
		      (int)REMAPPR_HAPTIC_TRIGGER_LEN);
	zassert_equal(remappr_haptic_decode(buf, &got), 0);
	zassert_equal(got.effect, t.effect);
	zassert_equal(got.intensity, t.intensity);
	zassert_equal(got.duration_ms, t.duration_ms);
}

ZTEST(haptic_codec, test_golden_layout)
{
	/* FROZEN wire body — editing this array is a protocol break. */
	static const uint8_t golden[REMAPPR_HAPTIC_TRIGGER_LEN] = {
		0x03,       /* effect = BUZZ */
		0x80,       /* intensity = 128 */
		0xE8, 0x03, /* duration = 1000 ms, little-endian */
	};
	struct remappr_haptic_trigger t = {
		.effect = REMAPPR_HAPTIC_BUZZ, .intensity = 128,
		.duration_ms = 1000,
	};
	uint8_t buf[REMAPPR_HAPTIC_TRIGGER_LEN];

	zassert_equal(remappr_haptic_encode(&t, buf),
		      (int)REMAPPR_HAPTIC_TRIGGER_LEN);
	zassert_mem_equal(buf, golden, sizeof(golden), "wire layout drift");
}

ZTEST(haptic_codec, test_decode_rejects_unknown_effect)
{
	uint8_t buf[REMAPPR_HAPTIC_TRIGGER_LEN] = {
		REMAPPR_HAPTIC_EFFECT_COUNT, 0xFF, 0x00, 0x00,
	};
	struct remappr_haptic_trigger got;

	zassert_equal(remappr_haptic_decode(buf, &got), -EINVAL,
		      "unknown effect must be rejected (§36)");
}

ZTEST(haptic_codec, test_null_args)
{
	uint8_t buf[REMAPPR_HAPTIC_TRIGGER_LEN];
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_CLICK};

	zassert_equal(remappr_haptic_encode(NULL, buf), -EINVAL);
	zassert_equal(remappr_haptic_encode(&t, NULL), -EINVAL);
	zassert_equal(remappr_haptic_decode(NULL, &t), -EINVAL);
	zassert_equal(remappr_haptic_decode(buf, NULL), -EINVAL);
}

/* ---- envelope ------------------------------------------------------------ */

/* &haptic (audit 2026-11 E #34): the key's code is the effect. */
ZTEST(haptic_codec, test_from_key_maps_code_to_effect)
{
	struct remappr_haptic_trigger t = {0};

	zassert_equal(remappr_haptic_from_key(REMAPPR_HAPTIC_DOUBLE_CLICK, &t), 0);
	zassert_equal(t.effect, REMAPPR_HAPTIC_DOUBLE_CLICK);
	zassert_equal(t.intensity, 255, "full intensity");
	zassert_equal(t.duration_ms, 0, "the effect's own length");
}

ZTEST(haptic_codec, test_from_key_rejects_unknown_effect)
{
	struct remappr_haptic_trigger t;

	zassert_equal(remappr_haptic_from_key(REMAPPR_HAPTIC_EFFECT_COUNT, &t), -EINVAL);
	zassert_equal(remappr_haptic_from_key(0x0101, &t), -EINVAL, "high byte set");
	zassert_equal(remappr_haptic_from_key(REMAPPR_HAPTIC_CLICK, NULL), -EINVAL);
}

ZTEST_SUITE(haptic_envelope, NULL, NULL, NULL, NULL, NULL);

ZTEST(haptic_envelope, test_none_is_silent)
{
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_NONE,
					   .intensity = 255};

	zassert_equal(remappr_haptic_duration(&t), 0, "NONE has no span");
	zassert_equal(remappr_haptic_amplitude(&t, 0), 0, "NONE is silent");
}

ZTEST(haptic_envelope, test_click_pulse_then_zero)
{
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_CLICK,
					   .intensity = 200};

	zassert_equal(remappr_haptic_duration(&t), REMAPPR_HAPTIC_PULSE_MS);
	zassert_equal(remappr_haptic_amplitude(&t, 0), 200, "pulse on");
	zassert_equal(remappr_haptic_amplitude(&t, REMAPPR_HAPTIC_PULSE_MS - 1),
		      200, "still on just before end");
	zassert_equal(remappr_haptic_amplitude(&t, REMAPPR_HAPTIC_PULSE_MS), 0,
		      "off at end");
	zassert_equal(remappr_haptic_amplitude(&t, 1000), 0, "off long after");
}

ZTEST(haptic_envelope, test_double_click_has_gap)
{
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_DOUBLE_CLICK,
					   .intensity = 150};
	uint32_t p = REMAPPR_HAPTIC_PULSE_MS;
	uint32_t g = REMAPPR_HAPTIC_GAP_MS;

	zassert_equal(remappr_haptic_amplitude(&t, 0), 150, "pulse 1 on");
	zassert_equal(remappr_haptic_amplitude(&t, p + 1), 0, "silent in gap");
	zassert_equal(remappr_haptic_amplitude(&t, p + g + 1), 150, "pulse 2 on");
	zassert_equal(remappr_haptic_amplitude(&t, p + g + p), 0, "off at end");
}

ZTEST(haptic_envelope, test_buzz_constant_for_duration)
{
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_BUZZ,
					   .intensity = 99, .duration_ms = 200};

	zassert_equal(remappr_haptic_duration(&t), 200);
	zassert_equal(remappr_haptic_amplitude(&t, 0), 99);
	zassert_equal(remappr_haptic_amplitude(&t, 100), 99, "steady mid-buzz");
	zassert_equal(remappr_haptic_amplitude(&t, 199), 99, "steady to the end");
	zassert_equal(remappr_haptic_amplitude(&t, 200), 0, "off at duration");
}

ZTEST(haptic_envelope, test_ramp_increases)
{
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_RAMP,
					   .intensity = 240, .duration_ms = 240};

	zassert_equal(remappr_haptic_amplitude(&t, 0), 0, "ramp starts at 0");
	zassert_equal(remappr_haptic_amplitude(&t, 120), 120, "halfway");
	zassert_true(remappr_haptic_amplitude(&t, 200) >
			     remappr_haptic_amplitude(&t, 100),
		     "monotonic rise");
	zassert_equal(remappr_haptic_amplitude(&t, 240), 0, "off at duration");
}

ZTEST(haptic_envelope, test_buzz_default_duration_when_zero)
{
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_BUZZ,
					   .intensity = 50, .duration_ms = 0};

	zassert_true(remappr_haptic_duration(&t) > 0,
		     "zero duration falls back to a default span");
}
