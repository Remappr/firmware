/*
 * Sensor settings — value rules and config checks (sensor-settings plan §2,
 * §4): finding a setting, checking and snapping a value by type, gated
 * options, and a config's TBL_SENSOR entries against the sensors present.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip ztest cases for lib/sensors/settings, no abstraction

#include <errno.h>

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/sensor.h>

#include "fixture.h"

ZTEST_SUITE(sensor_values, NULL, NULL, NULL, NULL, NULL);

ZTEST(sensor_values, test_find)
{
	zassert_equal(remappr_sensor_setting_index(&fx_desc, REMAPPR_SENSOR_ANGLE_TUNE), 2);
	zassert_equal(remappr_sensor_setting_index(&fx_desc, REMAPPR_SENSOR_STAY_AWAKE), -1);
	zassert_equal_ptr(remappr_sensor_setting_find(&fx_desc, REMAPPR_SENSOR_ANGLE_SNAP),
			  &fx_settings[1]);
	zassert_is_null(remappr_sensor_setting_find(&fx_desc, REMAPPR_SENSOR_MOTION_SYNC));
	zassert_equal_ptr(
		remappr_sensor_procedure_find(&fx_desc, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION),
		&fx_procedures[0]);
	zassert_is_null(remappr_sensor_procedure_find(&fx_bare, 1));
}

ZTEST(sensor_values, test_check_by_type)
{
	const struct remappr_sensor_setting *lift = &fx_settings[0];
	const struct remappr_sensor_setting *snap = &fx_settings[1];
	const struct remappr_sensor_setting *tune = &fx_settings[2];
	const struct remappr_sensor_setting odd = {.type = 9};

	zassert_ok(remappr_sensor_value_check(snap, 0));
	zassert_ok(remappr_sensor_value_check(snap, 1));
	zassert_equal(remappr_sensor_value_check(snap, 2), -EINVAL);

	zassert_ok(remappr_sensor_value_check(tune, -30));
	zassert_ok(remappr_sensor_value_check(tune, 30));
	zassert_equal(remappr_sensor_value_check(tune, 31), -EINVAL);
	zassert_equal(remappr_sensor_value_check(tune, -31), -EINVAL);

	zassert_ok(remappr_sensor_value_check(lift, REMAPPR_SENSOR_LIFT_2MM));
	zassert_ok(remappr_sensor_value_check(lift, REMAPPR_SENSOR_LIFT_CALIBRATED));
	zassert_equal(remappr_sensor_value_check(lift, 15), -EINVAL);

	zassert_equal(remappr_sensor_value_check(&odd, 0), -EINVAL);
}

ZTEST(sensor_values, test_snap_rounds_to_the_step_inside_the_range)
{
	const struct remappr_sensor_setting *rest2 = &fx_settings[3];
	const struct remappr_sensor_setting coarse = {
		.type = REMAPPR_SENSOR_TYPE_INT, .min = 0, .max = 10, .step = 4,
	};

	zassert_equal(remappr_sensor_value_snap(rest2, 5), 4);
	zassert_equal(remappr_sensor_value_snap(rest2, 6), 8);
	zassert_equal(remappr_sensor_value_snap(rest2, 1), 4);
	zassert_equal(remappr_sensor_value_snap(rest2, 5000), 1020);
	/* The nearest step past max (12) rounds down to the last inside (8). */
	zassert_equal(remappr_sensor_value_snap(&coarse, 9), 8);
	/* Other types pass through. */
	zassert_equal(remappr_sensor_value_snap(&fx_settings[0], 20), 20);
}

ZTEST(sensor_values, test_gated_options)
{
	zassert_true(remappr_sensor_value_gated(&fx_settings[0], REMAPPR_SENSOR_LIFT_CALIBRATED));
	zassert_false(remappr_sensor_value_gated(&fx_settings[0], REMAPPR_SENSOR_LIFT_1MM));
	zassert_false(remappr_sensor_value_gated(&fx_settings[1], 1));
}

static const struct remappr_sensor_desc *const two[] = {&fx_desc, &fx_bare};

static int check(const struct remappr_sensor_entry *e, uint16_t n)
{
	return remappr_sensor_entries_check(e, n, two, 2);
}

ZTEST(sensor_values, test_entries_that_fit)
{
	const struct remappr_sensor_entry ok[] = {
		{0, REMAPPR_SENSOR_LIFT_CUTOFF, REMAPPR_SENSOR_LIFT_CALIBRATED},
		{0, REMAPPR_SENSOR_ANGLE_TUNE, -12},
		{0, REMAPPR_SENSOR_REST2_PERIOD_MS, 6}, /* off-step is snapped at apply */
	};

	zassert_equal(check(ok, 3), REMAPPR_CONFIG_OK);
	zassert_equal(check(ok, 0), REMAPPR_CONFIG_OK);
}

ZTEST(sensor_values, test_entries_refused)
{
	const struct remappr_sensor_entry no_sensor[] = {{2, REMAPPR_SENSOR_ANGLE_SNAP, 1}};
	const struct remappr_sensor_entry not_listed[] = {{1, REMAPPR_SENSOR_ANGLE_SNAP, 1}};
	const struct remappr_sensor_entry personality[] = {{0, REMAPPR_SENSOR_RESOLUTION, 800}};
	const struct remappr_sensor_entry out_of_range[] = {{0, REMAPPR_SENSOR_ANGLE_TUNE, 40}};
	const struct remappr_sensor_entry twice[] = {
		{0, REMAPPR_SENSOR_ANGLE_SNAP, 1},
		{0, REMAPPR_SENSOR_ANGLE_SNAP, 0},
	};

	zassert_equal(check(no_sensor, 1), REMAPPR_CONFIG_ERR_REFERENCE);
	zassert_equal(check(not_listed, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(check(personality, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(check(out_of_range, 1), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(check(twice, 2), REMAPPR_CONFIG_ERR_BOUNDS);
}
