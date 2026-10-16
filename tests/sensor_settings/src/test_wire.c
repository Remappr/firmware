/*
 * Sensor settings — SENSOR-namespace replies (sensor-settings plan §3):
 * byte-locked goldens the client parses, GET_SENSORS paging, and the 48-byte
 * unsealed-chunk budget every read must fit.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip ztest cases for lib/sensors/settings wire encoders, no abstraction

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/sensor.h>

#include "fixture.h"

/* The unsealed chunk a reply must fit (control.h REMAPPR_CONTROL_MAX_UNSEALED_CHUNK). */
#define UNSEALED_CHUNK 48U

ZTEST_SUITE(sensor_wire, NULL, NULL, NULL, NULL, NULL);

static const struct remappr_sensor_desc *const two[] = {&fx_desc, &fx_bare};

#define ZASSERT_BYTES(buf, len, golden)                                                    \
	do {                                                                               \
		zassert_equal((len), sizeof(golden), "len %u", (unsigned int)(len));       \
		zassert_mem_equal((buf), (golden), sizeof(golden));                        \
	} while (0)

ZTEST(sensor_wire, test_sensors_golden)
{
	static const uint8_t golden[] = {
		0x01, 0x02, 0x02,
		0x00, 0x01, 0x95, 0x33, 0x05, 0x01, 0x02,
		0x08, 'F', 'A', 'K', 'E', '3', '3', '9', '5',
		0x01, 0x03, 0x01, 0x00, 0x00, 0x00, 0x00,
		0x04, 'B', 'A', 'R', 'E',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_sensor_enc_sensors(two, 2, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
}

ZTEST(sensor_wire, test_sensors_page)
{
	uint8_t buf[64];
	uint16_t len = 0;

	/* Room for one: the reply says total 2, n 1; ask again from 1. */
	zassert_ok(remappr_sensor_enc_sensors(two, 2, 0, buf, 19, &len));
	zassert_equal(len, 19);
	zassert_equal(buf[1], 2);
	zassert_equal(buf[2], 1);
	zassert_ok(remappr_sensor_enc_sensors(two, 2, 1, buf, sizeof(buf), &len));
	zassert_equal(buf[2], 1);
	zassert_equal(buf[3], 1, "the record carries its index");
	/* Past the end: an empty page, not an error. */
	zassert_ok(remappr_sensor_enc_sensors(two, 2, 2, buf, sizeof(buf), &len));
	zassert_equal(len, 3);
	zassert_equal(buf[2], 0);
	/* Not even one record fits. */
	zassert_equal(remappr_sensor_enc_sensors(two, 2, 0, buf, 10, &len), -ENOSPC);
}

ZTEST(sensor_wire, test_setting_int_golden)
{
	static const uint8_t golden[] = {
		0x01, 0x12, 0x02, 0x00, 0x03,
		0xF4, 0xFF, 0xFF, 0xFF, /* value -12   */
		0x00, 0x00, 0x00, 0x00, /* default 0   */
		0xE2, 0xFF, 0xFF, 0xFF, /* min -30     */
		0x1E, 0x00, 0x00, 0x00, /* max 30      */
		0x01, 0x00, 0x00, 0x00, /* step 1      */
		0x0A, 'A', 'n', 'g', 'l', 'e', ' ', 't', 'u', 'n', 'e',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_sensor_enc_setting(&fx_settings[2], -12, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
}

ZTEST(sensor_wire, test_setting_enum_golden)
{
	static const uint8_t golden[] = {
		0x01, 0x10, 0x03, 0x02, 0x00,
		0x14, 0x00, 0x00, 0x00, /* value 2 mm   */
		0x0A, 0x00, 0x00, 0x00, /* default 1 mm */
		0x03, 0x0A, 0x14, 0x00, /* 1 mm, 2 mm, calibrated */
		0x04, 0x01,             /* calibrated gated by lift calibration */
		0x04, 'L', 'i', 'f', 't',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_sensor_enc_setting(&fx_settings[0], REMAPPR_SENSOR_LIFT_2MM,
					      REMAPPR_SENSOR_LIFT_1MM, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
}

ZTEST(sensor_wire, test_setting_bool_golden)
{
	static const uint8_t golden[] = {
		0x01, 0x11, 0x01, 0x00, 0x00,
		0x01, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x04, 'S', 'n', 'a', 'p',
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_sensor_enc_setting(&fx_settings[1], 1, 0, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, golden);
	zassert_equal(remappr_sensor_enc_setting(&fx_settings[1], 1, 0, buf, 17, &len), -ENOSPC);
}

ZTEST(sensor_wire, test_longest_setting_fits_the_unsealed_chunk)
{
	const struct remappr_sensor_setting widest_int = {
		.id = 1, .type = REMAPPR_SENSOR_TYPE_INT, .name = "123456789012extra",
	};
	const struct remappr_sensor_setting widest_enum = {
		.id = 2, .type = REMAPPR_SENSOR_TYPE_ENUM, .option_count = 8,
		.name = "123456789012extra",
	};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_sensor_enc_setting(&widest_int, 0, 0, buf, sizeof(buf), &len));
	zassert_true(len <= UNSEALED_CHUNK, "INT %u", len);
	zassert_equal(buf[len - 13U], REMAPPR_SENSOR_NAME_MAX, "name cut to 12");
	zassert_ok(remappr_sensor_enc_setting(&widest_enum, 0, 0, buf, sizeof(buf), &len));
	zassert_true(len <= UNSEALED_CHUNK, "ENUM %u", len);
}

ZTEST(sensor_wire, test_procedure_status_metrics_applied)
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
	const struct remappr_sensor_status st = {
		.state = REMAPPR_SENSOR_STATE_RUNNING, .phase = 2, .progress = 1200,
		.total = 3000, .flags = REMAPPR_SENSOR_STATUS_HAS_RESULT,
	};
	const int32_t values[] = {150, 0};
	uint8_t buf[64];
	uint16_t len = 0;

	zassert_ok(remappr_sensor_enc_procedure(&fx_procedures[0], buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, proc);
	zassert_ok(remappr_sensor_enc_status(&st, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, status);
	zassert_ok(remappr_sensor_enc_metrics(&fx_desc, values, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, metrics);
	zassert_ok(remappr_sensor_enc_applied(800, buf, sizeof(buf), &len));
	ZASSERT_BYTES(buf, len, applied);
	zassert_equal(remappr_sensor_enc_status(&st, buf, 8, &len), -ENOSPC);
}
