/*
 * Sensor settings — SENSOR-namespace replies (sensor-settings plan §3):
 * byte-locked goldens the client parses, GET_SENSORS paging, and the 48-byte
 * unsealed-chunk budget every read must fit.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases for lib/parts/settings wire encoders, no abstraction

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/part.h>

#include "fixture.h"

/* The unsealed chunk a reply must fit (control.h REMAPPR_CONTROL_MAX_UNSEALED_CHUNK). */
#define UNSEALED_CHUNK 48U

ZTEST_SUITE(part_wire, NULL, NULL, NULL, NULL, NULL);

static const struct remappr_part_desc *const two[] = {&fx_desc, &fx_bare};

#define ZASSERT_BYTES(buf, len, golden)                                                    \
	do {                                                                               \
		zassert_equal((len), sizeof(golden), "len %u", (unsigned int)(len));       \
		zassert_mem_equal((buf), (golden), sizeof(golden));                        \
	} while (0)

ZTEST(part_wire, test_sensors_golden)
{
	static const uint8_t golden[] = {
		0x02, 0x02, 0x02,
		0x00, 0x01, 0x95, 0x33, 0x01, 0x05, 0x01, 0x02, 0x00,
		0x08, 'F', 'A', 'K', 'E', '3', '3', '9', '5',
		0x01, 0x03, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
		0x04, 'B', 'A', 'R', 'E',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_sensors(two, 2, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
}

ZTEST(part_wire, test_sensors_page)
{
	uint8_t buf[64];
	uint16_t len = 0;

	/* Room for one: the reply says total 2, n 1; ask again from 1. */
	zassert_ok(remappr_part_enc_sensors(two, 2, 0, buf, 21, &len));
	zassert_equal(len, 21);
	zassert_equal(buf[1], 2);
	zassert_equal(buf[2], 1);
	zassert_ok(remappr_part_enc_sensors(two, 2, 1, buf, sizeof(buf), &len));
	zassert_equal(buf[2], 1);
	zassert_equal(buf[3], 1, "the record carries its index");
	/* Past the end: an empty page, not an error. */
	zassert_ok(remappr_part_enc_sensors(two, 2, 2, buf, sizeof(buf), &len));
	zassert_equal(len, 3);
	zassert_equal(buf[2], 0);
	/* Not even one record fits. */
	zassert_equal(remappr_part_enc_sensors(two, 2, 0, buf, 10, &len), -ENOSPC);
}

ZTEST(part_wire, test_setting_int_golden)
{
	static const uint8_t golden[] = {
		0x02, 0x12, 0x02, 0x00, 0x03, 0x00,
		0xF4, 0xFF, 0xFF, 0xFF, /* value -12   */
		0x00, 0x00, 0x00, 0x00, /* default 0   */
		0xE2, 0xFF, 0xFF, 0xFF, /* min -30     */
		0x1E, 0x00, 0x00, 0x00, /* max 30      */
		0x01, 0x00, 0x00, 0x00, /* step 1      */
		0x0A, 'A', 'n', 'g', 'l', 'e', ' ', 't', 'u', 'n', 'e',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_setting(&fx_settings[2], 0, -12, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
}

ZTEST(part_wire, test_setting_enum_golden)
{
	static const uint8_t golden[] = {
		0x02, 0x10, 0x03, 0x02, 0x00, 0x00,
		0x14, 0x00, 0x00, 0x00, /* value 2 mm   */
		0x0A, 0x00, 0x00, 0x00, /* default 1 mm */
		0x03, 0x0A, 0x14, 0x00, /* 1 mm, 2 mm, calibrated */
		0x04, 0x01,             /* calibrated gated by lift calibration */
		0x04, 'L', 'i', 'f', 't',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_setting(&fx_settings[0], 0, REMAPPR_SENSOR_LIFT_2MM,
					      REMAPPR_SENSOR_LIFT_1MM, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
}

ZTEST(part_wire, test_setting_bool_golden)
{
	static const uint8_t golden[] = {
		0x02, 0x11, 0x01, 0x00, 0x00, 0x00,
		0x01, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x04, 'S', 'n', 'a', 'p',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_setting(&fx_settings[1], 0, 1, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
	zassert_equal(remappr_part_enc_setting(&fx_settings[1], 0, 1, 0, buf, 17, &len), -ENOSPC);
}

ZTEST(part_wire, test_longest_setting_fits_the_unsealed_chunk)
{
	const struct remappr_part_setting widest_int = {
		.id = 1, .type = REMAPPR_PART_TYPE_INT, .name = "123456789012extra",
	};
	const struct remappr_part_setting widest_enum = {
		.id = 2, .type = REMAPPR_PART_TYPE_ENUM, .option_count = 8,
		.name = "123456789012extra",
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_setting(&widest_int, 0, 0, 0, buf, sizeof(buf), &len));
	zassert_true(len <= UNSEALED_CHUNK, "INT %u", len);
	zassert_equal(buf[len - 13U], REMAPPR_PART_NAME_MAX, "name cut to 12");
	zassert_ok(remappr_part_enc_setting(&widest_enum, 0, 0, 0, buf, sizeof(buf), &len));
	zassert_true(len <= UNSEALED_CHUNK, "ENUM %u", len);
}

ZTEST(part_wire, test_procedure_status_metrics_applied)
{
	static const uint8_t proc[] = {0x01, 0x01, 0x02, 0x01,
				       0x08, 'L', 'i', 'f', 't', ' ', 'c', 'a', 'l'};
	static const uint8_t status[] = {0x01, 0x01, 0x02, 0xB0, 0x04, 0xB8, 0x0B, 0x00, 0x01};
	static const uint8_t metrics[] = {
		0x01, 0x02,
		0x01, 0x96, 0x00, 0x00, 0x00, 0xB6, 0x00, 0x00, 0x00,
		0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	};
	static const uint8_t applied[] = {0x20, 0x03, 0x00, 0x00};
	const struct remappr_part_status st = {
		.state = REMAPPR_PART_STATE_RUNNING, .phase = 2, .progress = 1200,
		.total = 3000, .flags = REMAPPR_PART_STATUS_HAS_RESULT,
	};
	const int32_t values[] = {150, 0};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_procedure(&fx_procedures[0], buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, proc);
	zassert_ok(remappr_part_enc_status(&st, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, status);
	zassert_ok(remappr_part_enc_metrics(&fx_desc, values, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, metrics);
	zassert_ok(remappr_part_enc_applied(800, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, applied);
	zassert_equal(remappr_part_enc_status(&st, buf, 8, &len), -ENOSPC);
}

ZTEST(part_wire, test_setting_carries_its_channel)
{
	const struct remappr_part_setting dz = {
		.id = REMAPPR_SENSOR_DEADZONE_INNER, .type = REMAPPR_PART_TYPE_INT,
		.flags = REMAPPR_PART_FLAG_PER_CHANNEL, .unit = REMAPPR_PART_UNIT_PERCENT,
		.min = 0, .max = 99, .step = 1, .name = "Inner",
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_setting(&dz, 4, 12, 5, buf, sizeof(buf), &len));
	zassert_equal(buf[0], 2);
	zassert_equal(buf[3], REMAPPR_PART_FLAG_PER_CHANNEL);
	zassert_equal(buf[5], 4, "channel");
	zassert_equal(buf[6], 12, "value");
	zassert_equal(buf[10], 5, "default");
}

ZTEST(part_wire, test_io_golden_and_page)
{
	static const struct remappr_part_io io[] = {
		{.kind = REMAPPR_PART_IO_ABS, .first_ch = 0, .count = 6, .a = 12},
		{.kind = REMAPPR_PART_IO_DISPLAY, .first_ch = 0, .count = 1, .a = 128, .b = 64},
	};
	const struct remappr_part_desc d = {.name = "IO", .io = io, .io_count = 2};
	static const uint8_t golden[] = {
		0x01, 0x02, 0x02,
		0x02, 0x00, 0x06, 0x00, 0x0C, 0x00, 0x00, 0x00,
		0x84, 0x00, 0x01, 0x00, 0x80, 0x00, 0x40, 0x00,
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_io(&d, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
	zassert_ok(remappr_part_enc_io(&d, 1, buf, sizeof(buf), &len));
	zassert_equal(buf[2], 1);
	zassert_equal(buf[3], REMAPPR_PART_IO_DISPLAY);
	zassert_ok(remappr_part_enc_io(&d, 0, buf, 11, &len));
	zassert_equal(buf[2], 1, "room for one");
}

ZTEST(part_wire, test_suggestions_golden)
{
	static const struct remappr_part_suggestion sg[] = {
		{REMAPPR_SENSOR_DEADZONE_INNER, 7},
		{REMAPPR_SENSOR_DEADZONE_OUTER, 3},
	};
	static const uint8_t golden[] = {
		0x01, 0x02,
		0x43, 0x07, 0x00, 0x00, 0x00,
		0x44, 0x03, 0x00, 0x00, 0x00,
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_suggestions(sg, 2, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
	zassert_ok(remappr_part_enc_suggestions(sg, 0, buf, sizeof(buf), &len));
	zassert_equal(len, 2);
	zassert_equal(remappr_part_enc_suggestions(sg, 2, buf, 11, &len), -ENOSPC);
}

ZTEST(part_wire, test_two_parts_fit_the_unsealed_chunk)
{
	const struct remappr_part_desc a = {.name = "123456789012extra"};
	const struct remappr_part_desc *const both[] = {&a, &a};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_part_enc_sensors(both, 2, 0, buf, UNSEALED_CHUNK, &len));
	zassert_equal(buf[2], 2, "two longest-named parts in one reply");
	zassert_true(len <= UNSEALED_CHUNK, "%u", len);
}
