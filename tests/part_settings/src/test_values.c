/*
 * Sensor settings — value rules and config checks (sensor-settings plan §2,
 * §4): finding a setting, checking and snapping a value by type, gated
 * options, and a config's TBL_SENSOR entries against the sensors present.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases for lib/parts/settings, no abstraction

#include <errno.h>

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/part.h>

#include "fixture.h"

ZTEST_SUITE(part_values, NULL, NULL, NULL, NULL, NULL);

ZTEST(part_values, test_find)
{
	zassert_equal(remappr_part_setting_index(&fx_desc, REMAPPR_SENSOR_ANGLE_TUNE), 2);
	zassert_equal(remappr_part_setting_index(&fx_desc, REMAPPR_SENSOR_STAY_AWAKE), -1);
	zassert_equal_ptr(remappr_part_setting_find(&fx_desc, REMAPPR_SENSOR_ANGLE_SNAP),
			  &fx_settings[1]);
	zassert_is_null(remappr_part_setting_find(&fx_desc, REMAPPR_SENSOR_MOTION_SYNC));
	zassert_equal_ptr(
		remappr_part_procedure_find(&fx_desc, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION),
		&fx_procedures[0]);
	zassert_is_null(remappr_part_procedure_find(&fx_bare, 1));
}

ZTEST(part_values, test_check_by_type)
{
	const struct remappr_part_setting *lift = &fx_settings[0];
	const struct remappr_part_setting *snap = &fx_settings[1];
	const struct remappr_part_setting *tune = &fx_settings[2];
	const struct remappr_part_setting odd = {.type = 9};

	zassert_ok(remappr_part_value_check(snap, 0));
	zassert_ok(remappr_part_value_check(snap, 1));
	zassert_equal(remappr_part_value_check(snap, 2), -EINVAL);

	zassert_ok(remappr_part_value_check(tune, -30));
	zassert_ok(remappr_part_value_check(tune, 30));
	zassert_equal(remappr_part_value_check(tune, 31), -EINVAL);
	zassert_equal(remappr_part_value_check(tune, -31), -EINVAL);

	zassert_ok(remappr_part_value_check(lift, REMAPPR_SENSOR_LIFT_2MM));
	zassert_ok(remappr_part_value_check(lift, REMAPPR_SENSOR_LIFT_CALIBRATED));
	zassert_equal(remappr_part_value_check(lift, 15), -EINVAL);

	zassert_equal(remappr_part_value_check(&odd, 0), -EINVAL);
}

ZTEST(part_values, test_snap_rounds_to_the_step_inside_the_range)
{
	const struct remappr_part_setting *rest2 = &fx_settings[3];
	const struct remappr_part_setting coarse = {
		.type = REMAPPR_PART_TYPE_INT, .min = 0, .max = 10, .step = 4,
	};

	zassert_equal(remappr_part_value_snap(rest2, 5), 4);
	zassert_equal(remappr_part_value_snap(rest2, 6), 8);
	zassert_equal(remappr_part_value_snap(rest2, 1), 4);
	zassert_equal(remappr_part_value_snap(rest2, 5000), 1020);
	/* The nearest step past max (12) rounds down to the last inside (8). */
	zassert_equal(remappr_part_value_snap(&coarse, 9), 8);
	/* Other types pass through. */
	zassert_equal(remappr_part_value_snap(&fx_settings[0], 20), 20);
}

ZTEST(part_values, test_gated_options)
{
	zassert_true(remappr_part_value_gated(&fx_settings[0], REMAPPR_SENSOR_LIFT_CALIBRATED));
	zassert_false(remappr_part_value_gated(&fx_settings[0], REMAPPR_SENSOR_LIFT_1MM));
	zassert_false(remappr_part_value_gated(&fx_settings[1], 1));
}

static const struct remappr_part_desc *const two[] = {&fx_desc, &fx_bare};

static int check(const struct remappr_part_entry *e, uint16_t n)
{
	return remappr_part_entries_check(e, n, two, 2);
}

ZTEST(part_values, test_entries_that_fit)
{
	const struct remappr_part_entry ok[] = {
		{0, REMAPPR_SENSOR_LIFT_CUTOFF, 0, REMAPPR_SENSOR_LIFT_CALIBRATED},
		{0, REMAPPR_SENSOR_ANGLE_TUNE, 0, -12},
		{0, REMAPPR_SENSOR_REST2_PERIOD_MS, 0, 6}, /* off-step is snapped at apply */
	};

	zassert_equal(check(ok, 3), REMAPPR_CONFIG_OK);
	zassert_equal(check(ok, 0), REMAPPR_CONFIG_OK);
}

ZTEST(part_values, test_entries_refused)
{
	const struct remappr_part_entry no_sensor[] = {{2, REMAPPR_SENSOR_ANGLE_SNAP, 0, 1}};
	const struct remappr_part_entry not_listed[] = {{1, REMAPPR_SENSOR_ANGLE_SNAP, 0, 1}};
	const struct remappr_part_entry personality[] = {{0, REMAPPR_SENSOR_RESOLUTION, 0, 800}};
	const struct remappr_part_entry out_of_range[] = {{0, REMAPPR_SENSOR_ANGLE_TUNE, 0, 40}};
	const struct remappr_part_entry twice[] = {
		{0, REMAPPR_SENSOR_ANGLE_SNAP, 0, 1},
		{0, REMAPPR_SENSOR_ANGLE_SNAP, 0, 0},
	};

	zassert_equal(check(no_sensor, 1), REMAPPR_CONFIG_ERR_REFERENCE);
	zassert_equal(check(not_listed, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(check(personality, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(check(out_of_range, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(check(twice, 2), REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(part_values, test_entries_and_channels)
{
	static const struct remappr_part_setting axes_settings[] = {
		{.id = REMAPPR_SENSOR_DEADZONE_INNER, .type = REMAPPR_PART_TYPE_INT,
		 .flags = REMAPPR_PART_FLAG_PER_CHANNEL, .min = 0, .max = 99, .step = 1},
		{.id = REMAPPR_SENSOR_ANGLE_SNAP, .type = REMAPPR_PART_TYPE_BOOL},
	};
	static const struct remappr_part_desc axes = {
		.name = "AXES", .cls = REMAPPR_SENSOR_CLASS_ANALOG, .channels = 4,
		.settings = axes_settings, .setting_count = 2,
	};
	const struct remappr_part_desc *const one[] = {&axes};
	const struct remappr_part_entry ok[] = {
		{0, REMAPPR_SENSOR_DEADZONE_INNER, 0, 5},
		{0, REMAPPR_SENSOR_DEADZONE_INNER, 3, 9}, /* same setting, another channel */
		{0, REMAPPR_SENSOR_ANGLE_SNAP, 0, 1},
	};
	const struct remappr_part_entry no_channel[] = {{0, REMAPPR_SENSOR_DEADZONE_INNER, 4, 5}};
	const struct remappr_part_entry not_per_channel[] = {{0, REMAPPR_SENSOR_ANGLE_SNAP, 1, 1}};
	const struct remappr_part_entry twice[] = {
		{0, REMAPPR_SENSOR_DEADZONE_INNER, 2, 5},
		{0, REMAPPR_SENSOR_DEADZONE_INNER, 2, 6},
	};

	zassert_equal(remappr_part_entries_check(ok, 3, one, 1), REMAPPR_CONFIG_OK);
	zassert_equal(remappr_part_entries_check(no_channel, 1, one, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(remappr_part_entries_check(not_per_channel, 1, one, 1),
		      REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(remappr_part_entries_check(twice, 2, one, 1), REMAPPR_CONFIG_ERR_BOUNDS);
}
