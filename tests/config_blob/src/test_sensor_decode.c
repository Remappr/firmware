/*
 * SENSOR decode suite (sensor-settings plan §4): TBL_SENSOR expands into
 * (sensor, registry id, value) entries; an absent table is none; the final gate
 * rejects an unknown version, a short or overrunning frame and more entries
 * than the caller holds (§21). Fitting the entries to the sensors present is
 * the sensor subsystem's check (tests/part_settings).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases for the TBL_SENSOR decoder, no abstraction

#include "blob_builder.h"
#include <zephyr/ztest.h>

ZTEST_SUITE(sensor_decode, NULL, NULL, NULL, NULL, NULL);

/* Sensor 0: lift cut-off 2 mm, angle snap on, angle tune -5 degrees. The
 * byte-locked golden the app's compiler mirrors. */
static const uint8_t golden[] = {
	0x03, 0x00,
	0x00, 0x10, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00,
	0x00, 0x11, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x00, 0x12, 0x00, 0x00, 0xFB, 0xFF, 0xFF, 0xFF,
};

static void blob(struct bb *b, uint16_t ver, const uint8_t *p, size_t n)
{
	bb_init(b);
	bb_table_begin(b, REMAPPR_TBL_SENSOR, ver);
	for (size_t i = 0; i < n; i++) {
		bb_put8(b, p[i]);
	}
	bb_table_end(b);
	bb_finalize(b, 2, 1, 1);
}

static int decode_ver(uint16_t ver, const uint8_t *p, size_t n,
		      struct remappr_part_entry *out, uint16_t cap, uint16_t *count)
{
	struct bb b;

	blob(&b, ver, p, n);
	return remappr_config_decode_sensor(b.buf, b.len, out, cap, count);
}

ZTEST(sensor_decode, test_golden)
{
	struct remappr_part_entry e[4];
	uint16_t n = 0;

	zassert_equal(decode_ver(1, golden, sizeof(golden), e, 4, &n), REMAPPR_CONFIG_OK);
	zassert_equal(n, 3);
	zassert_equal(e[0].sensor, 0);
	zassert_equal(e[0].id, REMAPPR_SENSOR_LIFT_CUTOFF);
	zassert_equal(e[0].value, REMAPPR_SENSOR_LIFT_2MM);
	zassert_equal(e[1].id, REMAPPR_SENSOR_ANGLE_SNAP);
	zassert_equal(e[1].value, 1);
	zassert_equal(e[2].id, REMAPPR_SENSOR_ANGLE_TUNE);
	zassert_equal(e[2].value, -5);
}

ZTEST(sensor_decode, test_absent_table_is_no_entries)
{
	struct remappr_part_entry e[1];
	uint16_t n = 7;
	struct bb b;

	bb_init(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_sensor(b.buf, b.len, e, 1, &n), REMAPPR_CONFIG_OK);
	zassert_equal(n, 0);
}

ZTEST(sensor_decode, test_unknown_version)
{
	struct remappr_part_entry e[4];
	uint16_t n;

	zassert_equal(decode_ver(0, golden, sizeof(golden), e, 4, &n),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
	zassert_equal(decode_ver(3, golden, sizeof(golden), e, 4, &n),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* TBL_PART v2: the reserved byte names a channel; a v1 table reads the same. */
ZTEST(sensor_decode, test_v2_channels)
{
	static const uint8_t v2[] = {
		0x02, 0x00,
		0x01, 0x43, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
		0x01, 0x43, 0x03, 0x00, 0x09, 0x00, 0x00, 0x00,
	};
	struct remappr_part_entry e[4];
	uint16_t n = 0;

	zassert_equal(decode_ver(2, v2, sizeof(v2), e, 4, &n), REMAPPR_CONFIG_OK);
	zassert_equal(n, 2);
	zassert_equal(e[0].sensor, 1);
	zassert_equal(e[0].ch, 0);
	zassert_equal(e[1].ch, 3);
	zassert_equal(e[1].value, 9);
	zassert_equal(decode_ver(2, golden, sizeof(golden), e, 4, &n), REMAPPR_CONFIG_OK,
		      "a v1 body is a valid v2 body");
	zassert_equal(decode_ver(1, v2, sizeof(v2), e, 4, &n), REMAPPR_CONFIG_ERR_TABLE_FRAME,
		      "v1 has no channels");
}

ZTEST(sensor_decode, test_short_and_overrunning_frames)
{
	static const uint8_t header_only[] = {0x01};
	static const uint8_t overrun[] = {0x02, 0x00, 0x00, 0x10, 0x00, 0x00,
					  0x14, 0x00, 0x00, 0x00};
	struct remappr_part_entry e[4];
	uint16_t n;

	zassert_equal(decode_ver(1, header_only, sizeof(header_only), e, 4, &n),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_equal(decode_ver(1, overrun, sizeof(overrun), e, 4, &n),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(sensor_decode, test_more_entries_than_held)
{
	struct remappr_part_entry e[2];
	uint16_t n;

	zassert_equal(decode_ver(1, golden, sizeof(golden), e, 2, &n),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(sensor_decode, test_bytes_past_the_entries_are_skipped)
{
	uint8_t longer[sizeof(golden) + 3];
	struct remappr_part_entry e[4];
	uint16_t n;

	memcpy(longer, golden, sizeof(golden));
	memset(&longer[sizeof(golden)], 0xAA, 3);
	zassert_equal(decode_ver(1, longer, sizeof(longer), e, 4, &n), REMAPPR_CONFIG_OK);
	zassert_equal(n, 3);
}
