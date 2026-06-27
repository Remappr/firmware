/*
 * Battery suite (P2): the state-of-charge curve (clamp / breakpoint /
 * interpolation / monotonicity) and the 4-byte telemetry codec (round-trip,
 * wire layout, bounds). Pure C, native_sim — the curve and codec are the
 * "testable now" half; the devicetree measurement backend is bench-gated.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/battery.h>
#include <errno.h>
#include <zephyr/ztest.h>

/* ---- state-of-charge curve ----------------------------------------------- */

ZTEST(battery, test_soc_clamps_full)
{
	zassert_equal(remappr_battery_soc_from_mv(4200), 100, "at full");
	zassert_equal(remappr_battery_soc_from_mv(4500), 100, "above full clamps");
}

ZTEST(battery, test_soc_clamps_empty)
{
	zassert_equal(remappr_battery_soc_from_mv(3300), 0, "at empty");
	zassert_equal(remappr_battery_soc_from_mv(3000), 0, "below empty clamps");
	zassert_equal(remappr_battery_soc_from_mv(0), 0, "zero clamps");
}

ZTEST(battery, test_soc_breakpoints_exact)
{
	/* At a table voltage the curve returns the table percentage exactly. */
	zassert_equal(remappr_battery_soc_from_mv(4000), 80, "4.00 V");
	zassert_equal(remappr_battery_soc_from_mv(3820), 50, "3.82 V");
	zassert_equal(remappr_battery_soc_from_mv(3680), 10, "3.68 V");
}

ZTEST(battery, test_soc_interpolates)
{
	/* 4050 mV sits halfway between (4000,80) and (4100,90) -> 85 %. */
	zassert_equal(remappr_battery_soc_from_mv(4050), 85, "linear interp");
}

ZTEST(battery, test_soc_is_monotonic)
{
	uint8_t prev = 0;

	for (uint16_t mv = 3000; mv <= 4300; mv += 5) {
		uint8_t soc = remappr_battery_soc_from_mv(mv);

		zassert_true(soc >= prev, "soc must not drop as mv rises");
		zassert_true(soc <= 100, "soc never exceeds 100");
		prev = soc;
	}
}

/* ---- telemetry codec ----------------------------------------------------- */

ZTEST(battery, test_frame_round_trip)
{
	struct remappr_battery_reading in = {
		.millivolts = 3942,
		.soc_percent = 73,
		.charging = true,
	};
	uint8_t buf[REMAPPR_BATTERY_FRAME_LEN];
	struct remappr_battery_reading out;

	zassert_equal(remappr_battery_frame_encode(&in, buf, sizeof(buf)),
		      REMAPPR_BATTERY_FRAME_LEN, "encode len");
	zassert_equal(remappr_battery_frame_decode(buf, sizeof(buf), &out),
		      REMAPPR_BATTERY_FRAME_LEN, "decode len");
	zassert_equal(out.millivolts, in.millivolts, "mv preserved");
	zassert_equal(out.soc_percent, in.soc_percent, "soc preserved");
	zassert_true(out.charging, "charging preserved");
}

ZTEST(battery, test_frame_wire_layout)
{
	struct remappr_battery_reading in = {
		.millivolts = 0x0F3A, /* LE -> 3A 0F */
		.soc_percent = 0x55,
		.charging = false,
	};
	uint8_t buf[REMAPPR_BATTERY_FRAME_LEN];

	(void)remappr_battery_frame_encode(&in, buf, sizeof(buf));
	zassert_equal(buf[0], 0x55, "soc byte");
	zassert_equal(buf[1], 0x00, "flags clear when not charging");
	zassert_equal(buf[2], 0x3A, "mv low byte");
	zassert_equal(buf[3], 0x0F, "mv high byte");
}

ZTEST(battery, test_frame_unknown_round_trips)
{
	struct remappr_battery_reading in = {
		.millivolts = 0,
		.soc_percent = REMAPPR_BATTERY_SOC_UNKNOWN,
		.charging = false,
	};
	uint8_t buf[REMAPPR_BATTERY_FRAME_LEN];
	struct remappr_battery_reading out;

	(void)remappr_battery_frame_encode(&in, buf, sizeof(buf));
	(void)remappr_battery_frame_decode(buf, sizeof(buf), &out);
	zassert_equal(out.soc_percent, REMAPPR_BATTERY_SOC_UNKNOWN, "unknown kept");
}

ZTEST(battery, test_frame_bounds)
{
	struct remappr_battery_reading r = {0};
	uint8_t buf[REMAPPR_BATTERY_FRAME_LEN];

	zassert_equal(remappr_battery_frame_encode(NULL, buf, sizeof(buf)),
		      -EINVAL, "null reading");
	zassert_equal(remappr_battery_frame_encode(&r, NULL, sizeof(buf)),
		      -EINVAL, "null buf");
	zassert_equal(remappr_battery_frame_encode(&r, buf, 3), -ENOSPC,
		      "short out buffer");
	zassert_equal(remappr_battery_frame_decode(buf, 3, &r), -EINVAL,
		      "short input");
	zassert_equal(remappr_battery_frame_decode(NULL, sizeof(buf), &r),
		      -EINVAL, "null input");
}

ZTEST_SUITE(battery, NULL, NULL, NULL, NULL, NULL);
