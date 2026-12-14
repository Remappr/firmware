/*
 * JOYSTICK decode suite (input-layout plan §4): TBL_JOYSTICK expands into a
 * remappr_joystick_config (hat ways + one config per analog input); an absent
 * table keeps the defaults; the final gate rejects a bad hat, a seventh or
 * repeated input, an entry out of range and a truncated frame (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases for the TBL_JOYSTICK decoder, no abstraction

#include "blob_builder.h"
#include <zephyr/ztest.h>

ZTEST_SUITE(joystick_decode, NULL, NULL, NULL, NULL, NULL);

/* 4-way hat; input 0 -> X aggressive, input 1 -> Y inverted; both 8 % inner,
 * 5 % outer. The byte-locked golden the app's compiler mirrors. */
static const uint8_t golden[] = {
	0x04, 0x02,
	0x00, 0x00, 0x00, 0x01, 0x08, 0x05, 0x00, 0x00,
	0x01, 0x01, 0x01, 0x00, 0x08, 0x05, 0x00, 0x00,
};

static void blob(struct bb *b, uint16_t ver, const uint8_t *p, size_t n)
{
	bb_init(b);
	bb_table_begin(b, REMAPPR_TBL_JOYSTICK, ver);
	for (size_t i = 0; i < n; i++) {
		bb_put8(b, p[i]);
	}
	bb_table_end(b);
	bb_finalize(b, 2, 1, 1);
}

static int decode(const uint8_t *p, size_t n, struct remappr_joystick_config *cfg)
{
	struct bb b;

	blob(&b, 1, p, n);
	return remappr_config_decode_joystick(b.buf, b.len, cfg);
}

ZTEST(joystick_decode, test_golden)
{
	struct remappr_joystick_config cfg;

	zassert_equal(decode(golden, sizeof(golden), &cfg), REMAPPR_CONFIG_OK);
	zassert_equal(cfg.hat_ways, 4);
	zassert_equal(cfg.axis_set, 0x03);
	zassert_equal(cfg.axis[0].out_axis, 0);
	zassert_equal(cfg.axis[0].curve, REMAPPR_JOY_CURVE_AGGRESSIVE);
	zassert_equal(cfg.axis[0].inner_pct, 8);
	zassert_equal(cfg.axis[0].outer_pct, 5);
	zassert_equal(cfg.axis[1].out_axis, 1);
	zassert_equal(cfg.axis[1].flags, REMAPPR_JOY_AXIS_FLAG_INVERT);
	/* Inputs the table leaves out keep their defaults. */
	zassert_equal(cfg.axis[2].out_axis, 2);
	zassert_equal(cfg.axis[5].curve, REMAPPR_JOY_CURVE_LINEAR);
}

ZTEST(joystick_decode, test_absent_table_keeps_defaults)
{
	struct bb b;
	struct remappr_joystick_config cfg;

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_joystick(b.buf, b.len, &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.hat_ways, REMAPPR_JOY_HAT_8WAY);
	zassert_equal(cfg.axis_set, 0);
	zassert_equal(cfg.axis[1].out_axis, 1);
}

ZTEST(joystick_decode, test_zero_hat_is_8way_and_tail_skipped)
{
	static const uint8_t p[] = {
		0x00, 0x01, 0x03, 0xFF, 0xFE, 0x03, 0x00, 0x00, 0x00, 0x00,
		0xAA, 0xBB, /* a later version's tail */
	};
	struct remappr_joystick_config cfg;

	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_OK);
	zassert_equal(cfg.hat_ways, REMAPPR_JOY_HAT_8WAY);
	zassert_equal(cfg.axis[3].out_axis, REMAPPR_JOY_AXIS_OFF);
	zassert_equal(cfg.axis[3].flags, REMAPPR_JOY_AXIS_FLAG_RADIAL,
		      "radial kept, unknown flag bits dropped");
	zassert_equal(cfg.axis[3].curve, REMAPPR_JOY_CURVE_PRECISE);
}

ZTEST(joystick_decode, test_bounds)
{
	struct remappr_joystick_config cfg;
	uint8_t p[sizeof(golden)];

	memcpy(p, golden, sizeof(p));
	p[0] = 6; /* hat ways */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(cfg.hat_ways, REMAPPR_JOY_HAT_8WAY, "defaults on refusal");

	memcpy(p, golden, sizeof(p));
	p[10] = 0; /* input 0 twice */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);

	memcpy(p, golden, sizeof(p));
	p[10] = 6; /* no seventh input */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);

	memcpy(p, golden, sizeof(p));
	p[3] = 6; /* no seventh axis */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);

	memcpy(p, golden, sizeof(p));
	p[5] = 4; /* unknown curve */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);

	memcpy(p, golden, sizeof(p));
	p[6] = 60;
	p[7] = 40; /* deadzones cover the whole range */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);

	memcpy(p, golden, sizeof(p));
	p[1] = 7; /* more entries than inputs */
	zassert_equal(decode(p, sizeof(p), &cfg), REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(joystick_decode, test_frame_and_version)
{
	struct remappr_joystick_config cfg;
	struct bb b;

	zassert_equal(decode(golden, sizeof(golden) - 1, &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME, "second entry cut short");
	zassert_equal(decode(golden, 1, &cfg), REMAPPR_CONFIG_ERR_TABLE_FRAME);

	blob(&b, 3, golden, sizeof(golden));
	zassert_equal(remappr_config_decode_joystick(b.buf, b.len, &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
	blob(&b, 0, golden, sizeof(golden));
	zassert_equal(remappr_config_decode_joystick(b.buf, b.len, &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* v2: the report axes only; the shaping is the AXES part's (TBL_PART). */
ZTEST(joystick_decode, test_v2_meaning_only)
{
	static const uint8_t v2[] = {0x08, 0x02, 0x00, 0x01, 0x01, 0xFF};
	struct remappr_joystick_config cfg;
	struct bb b;

	blob(&b, 2, v2, sizeof(v2));
	zassert_equal(remappr_config_decode_joystick(b.buf, b.len, &cfg), REMAPPR_CONFIG_OK);
	zassert_equal(cfg.version, 2);
	zassert_equal(cfg.hat_ways, 8);
	zassert_equal(cfg.axis_set, 0x03);
	zassert_equal(cfg.axis[0].out_axis, 1, "input 0 on Y");
	zassert_equal(cfg.axis[1].out_axis, REMAPPR_JOY_AXIS_OFF, "input 1 off");
	zassert_equal(cfg.axis[0].flags, 0, "no shaping in v2");
	zassert_equal(cfg.axis[0].inner_pct, 0);

	zassert_equal(decode(golden, sizeof(golden), &cfg), REMAPPR_CONFIG_OK);
	zassert_equal(cfg.version, 1, "v1 says so, for its legacy shaping");
	zassert_equal(remappr_config_decode_joystick(NULL, 0, &cfg), REMAPPR_CONFIG_OK);
	zassert_equal(cfg.version, 0, "absent");
}
