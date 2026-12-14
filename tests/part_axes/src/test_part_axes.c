/*
 * Analog axes as an AXES part (drivers/input/analog_axis/remappr_analog_axis_adapter.c,
 * docs/protocols/part-wire-v1.md): one analog-axis node on the emulated ADC is one part
 * with two channels. Its shaping is PER_CHANNEL settings, layered default →
 * an older table's entries → TBL_PART → live; its calibration is a
 * PER_CHANNEL procedure (BEGIN, NEXT to centre, NEXT to finish, UNDO), whose
 * finished capture suggests deadzones.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the analog-axis part adapter, no abstraction

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/part_axes.h>
#include <remappr/part_registry.h>

#include "blob_builder.h"

#define PROC REMAPPR_SENSOR_PROC_AXIS_CALIBRATION

static const struct device *const stick = DEVICE_DT_GET(DT_NODELABEL(stick));

static int32_t setting(uint8_t ch, uint8_t id)
{
	int32_t v = -1;

	zassert_ok(remappr_part_at(0)->api->get(stick, ch, id, &v));
	return v;
}

/* A blob whose TBL_PART v2 holds @p e. */
static void part_blob(struct bb *b, const struct remappr_part_entry *e, uint8_t n)
{
	bb_init(b);
	bb_table_begin(b, REMAPPR_TBL_SENSOR, 2);
	bb_put16(b, n);
	for (uint8_t i = 0; i < n; i++) {
		bb_put8(b, e[i].sensor);
		bb_put8(b, e[i].id);
		bb_put8(b, e[i].ch);
		bb_put8(b, 0);
		bb_put32(b, (uint32_t)e[i].value);
	}
	bb_table_end(b);
	bb_finalize(b, 2, 1, 1);
}

static void *suite_setup(void)
{
	/* The board's stick starts radial: that is its default, set before the
	 * parts settle. */
	zassert_ok(remappr_axes_preset(0, REMAPPR_SENSOR_AXIS_RADIAL, 1));
	zassert_ok(remappr_axes_preset(1, REMAPPR_SENSOR_AXIS_RADIAL, 1));
	zassert_ok(remappr_part_start());
	return NULL;
}

ZTEST_SUITE(part_axes, NULL, suite_setup, NULL, NULL, NULL);

ZTEST(part_axes, test_1_one_part_two_channels)
{
	const struct remappr_part_desc *d = remappr_part_at(0)->desc;

	zassert_equal(remappr_part_count(), 1);
	zassert_equal(d->cls, REMAPPR_SENSOR_CLASS_ANALOG);
	zassert_equal(remappr_part_channels(d), 2);
	zassert_equal(d->io_count, 1);
	zassert_equal(d->io[0].kind, REMAPPR_PART_IO_ABS);
	zassert_equal(d->io[0].count, 2);
	zassert_equal(remappr_axes_count(), 2);

	uint8_t part = 9;
	uint8_t ch = 9;

	zassert_ok(remappr_axes_locate(1, &part, &ch));
	zassert_equal(part, 0);
	zassert_equal(ch, 1);
	zassert_equal(remappr_axes_feed(stick, INPUT_ABS_Y, 100), 1, "Y is input 1");
	zassert_equal(remappr_axes_feed(stick, INPUT_ABS_Z, 100), -1, "no such axis");
}

ZTEST(part_axes, test_2_preset_is_the_default)
{
	zassert_equal(remappr_part_config_apply(NULL, 0), REMAPPR_CONFIG_OK);
	zassert_equal(setting(0, REMAPPR_SENSOR_AXIS_RADIAL), 1);
	zassert_true(remappr_axes_radial(0));
	zassert_true(remappr_axes_radial(1), "a pair");

	/* A radial stick's two values come from one shaping pass. */
	int16_t v[2] = {0};
	uint8_t first = 9U;

	(void)remappr_axes_feed(stick, INPUT_ABS_X, 900);
	(void)remappr_axes_feed(stick, INPUT_ABS_Y, 300);
	zassert_equal(remappr_axes_values(1, v, &first), 2, "both inputs");
	zassert_equal(first, 0, "from the stick's first input");
	zassert_equal(v[0], remappr_axes_value(0));
	zassert_equal(v[1], remappr_axes_value(1));
}

ZTEST(part_axes, test_3_live_set_is_per_channel)
{
	int32_t applied = 0;

	zassert_ok(remappr_part_live_set(0, 1, REMAPPR_SENSOR_DEADZONE_INNER, 10, &applied));
	zassert_equal(applied, 10);
	zassert_equal(remappr_axes_shape(1)->inner_pct, 10);
	zassert_equal(remappr_axes_shape(0)->inner_pct, 0, "channel 0 untouched");
	zassert_equal(remappr_part_live_set(0, 1, REMAPPR_SENSOR_DEADZONE_OUTER, 95, &applied),
		      -EINVAL, "inner + outer must stay under 100");
	zassert_equal(remappr_part_live_set(0, 2, REMAPPR_SENSOR_DEADZONE_INNER, 5, &applied),
		      -EINVAL, "no channel 2");
	zassert_equal(remappr_part_config_apply(NULL, 0), REMAPPR_CONFIG_OK);
	zassert_equal(remappr_axes_shape(1)->inner_pct, 0, "a commit ends the live value");
}

ZTEST(part_axes, test_4_tbl_part_over_an_older_table)
{
	const struct remappr_part_entry old[] = {
		{0, REMAPPR_SENSOR_DEADZONE_INNER, 0, 7},
		{0, REMAPPR_SENSOR_AXIS_INVERT, 1, 1},
	};
	const struct remappr_part_entry now[] = {{0, REMAPPR_SENSOR_DEADZONE_INNER, 0, 12}};
	struct bb b;

	remappr_part_legacy_set(old, ARRAY_SIZE(old));
	zassert_equal(remappr_part_config_apply(NULL, 0), REMAPPR_CONFIG_OK);
	zassert_equal(setting(0, REMAPPR_SENSOR_DEADZONE_INNER), 7, "the older table's");
	zassert_equal(setting(1, REMAPPR_SENSOR_AXIS_INVERT), 1);

	part_blob(&b, now, ARRAY_SIZE(now));
	zassert_equal(remappr_part_config_check(b.buf, b.len), REMAPPR_CONFIG_OK);
	zassert_equal(remappr_part_config_apply(b.buf, b.len), REMAPPR_CONFIG_OK);
	zassert_equal(setting(0, REMAPPR_SENSOR_DEADZONE_INNER), 12, "TBL_PART wins");
	zassert_equal(setting(1, REMAPPR_SENSOR_AXIS_INVERT), 1, "the rest still the older's");

	remappr_part_legacy_set(NULL, 0);
	zassert_equal(remappr_part_config_apply(NULL, 0), REMAPPR_CONFIG_OK);
	zassert_equal(setting(0, REMAPPR_SENSOR_DEADZONE_INNER), 0);
	zassert_equal(setting(1, REMAPPR_SENSOR_AXIS_INVERT), 0);
}

/* Sweep input @p input from @p lo to @p hi and back to rest at @p rest. */
static void sweep(uint8_t input, int32_t lo, int32_t hi, int32_t rest)
{
	const uint16_t code = input ? INPUT_ABS_Y : INPUT_ABS_X;

	for (int32_t v = rest; v >= lo; v -= 64) {
		(void)remappr_axes_feed(stick, code, v);
	}
	for (int32_t v = lo; v <= hi; v += 64) {
		(void)remappr_axes_feed(stick, code, v);
	}
	(void)remappr_axes_feed(stick, code, rest);
}

static uint8_t run(uint8_t ch, uint8_t step, struct remappr_part_status *st)
{
	return (uint8_t)-remappr_part_run(0, ch, PROC, step, st);
}

ZTEST(part_axes, test_5_calibration_undo_and_suggestions)
{
	struct remappr_part_status st;
	struct remappr_part_suggestion sg[REMAPPR_PART_SUGGEST_MAX];

	zassert_false(remappr_axes_calibrated(0));
	zassert_equal(run(REMAPPR_PART_CH_ALL, REMAPPR_PART_STEP_NEXT, &st), EINVAL,
		      "nothing to go on from");
	zassert_ok(run(REMAPPR_PART_CH_ALL, REMAPPR_PART_STEP_BEGIN, &st));
	zassert_equal(st.state, REMAPPR_PART_STATE_RUNNING);
	zassert_equal(st.phase, 1);
	sweep(0, 200, 3900, 2000);
	sweep(1, 300, 3800, 2100);
	zassert_ok(run(REMAPPR_PART_CH_ALL, REMAPPR_PART_STEP_NEXT, &st));
	zassert_equal(st.phase, 2, "the centre taken");
	zassert_ok(run(REMAPPR_PART_CH_ALL, REMAPPR_PART_STEP_NEXT, &st));
	zassert_equal(st.state, REMAPPR_PART_STATE_DONE);
	zassert_true(st.flags & REMAPPR_PART_STATUS_HAS_RESULT);
	zassert_true(remappr_axes_calibrated(0));
	zassert_true(remappr_axes_calibrated(1));
	zassert_equal(remappr_axes_cal(0)->min, 200);
	zassert_between_inclusive(remappr_axes_cal(1)->max, 3700, 3800, "the furthest it reached");

	zassert_true(remappr_part_suggest(0, 0, PROC, sg, ARRAY_SIZE(sg)) >= 0);
	zassert_equal(remappr_part_suggest(0, 2, PROC, sg, ARRAY_SIZE(sg)), -EINVAL);

	/* UNDO goes back to the board default, a second UNDO forward again. */
	zassert_true(remappr_axes_can_undo(0));
	zassert_ok(run(0, REMAPPR_PART_STEP_UNDO, &st));
	zassert_false(remappr_axes_calibrated(0));
	zassert_equal(remappr_axes_cal(0)->min, 0, "the driver's range");
	zassert_true(remappr_axes_calibrated(1), "channel 1 kept its own");
	zassert_ok(run(0, REMAPPR_PART_STEP_UNDO, &st));
	zassert_equal(remappr_axes_cal(0)->min, 200);

	zassert_ok(run(REMAPPR_PART_CH_ALL, REMAPPR_PART_STEP_RESET, &st));
	zassert_false(remappr_axes_calibrated(0));
	zassert_false(remappr_axes_calibrated(1));
}

ZTEST(part_axes, test_6_value_follows_calibration_and_shape)
{
	int32_t applied = 0;

	zassert_ok(remappr_part_live_set(0, 0, REMAPPR_SENSOR_AXIS_RADIAL, 0, &applied));
	zassert_ok(remappr_part_live_set(0, 1, REMAPPR_SENSOR_AXIS_RADIAL, 0, &applied));
	(void)remappr_axes_feed(stick, INPUT_ABS_X, 4095);
	zassert_equal(remappr_axes_value(0), 32767, "full at the driver's top");
	zassert_ok(remappr_part_live_set(0, 0, REMAPPR_SENSOR_AXIS_INVERT, 1, &applied));
	zassert_equal(remappr_axes_value(0), -32767, "inverted");
	zassert_equal(remappr_part_config_apply(NULL, 0), REMAPPR_CONFIG_OK);
}
