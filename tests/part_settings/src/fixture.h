/*
 * A sensor descriptor for the sensor-settings suites: one of each setting
 * shape (a gated ENUM, a BOOL, a signed INT, a stepped INT, a personality
 * one), a procedure with a result, two metrics.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip test fixture data, no logic

#ifndef TESTS_SENSOR_SETTINGS_FIXTURE_H_
#define TESTS_SENSOR_SETTINGS_FIXTURE_H_

#include <remappr/part.h>

static const struct remappr_part_setting fx_settings[] = {
	{
		.id = REMAPPR_SENSOR_LIFT_CUTOFF,
		.type = REMAPPR_PART_TYPE_ENUM,
		.flags = REMAPPR_PART_FLAG_NEEDS_PROCEDURE,
		.option_count = 3,
		.options = {REMAPPR_SENSOR_LIFT_1MM, REMAPPR_SENSOR_LIFT_2MM,
			    REMAPPR_SENSOR_LIFT_CALIBRATED},
		.gated_mask = 1U << 2,
		.procedure = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION,
		.name = "Lift",
	},
	{.id = REMAPPR_SENSOR_ANGLE_SNAP, .type = REMAPPR_PART_TYPE_BOOL, .name = "Snap"},
	{
		.id = REMAPPR_SENSOR_ANGLE_TUNE,
		.type = REMAPPR_PART_TYPE_INT,
		.unit = REMAPPR_PART_UNIT_DEG,
		.min = -30,
		.max = 30,
		.step = 1,
		.name = "Angle tune",
	},
	{
		.id = REMAPPR_SENSOR_REST2_PERIOD_MS,
		.type = REMAPPR_PART_TYPE_INT,
		.flags = REMAPPR_PART_FLAG_ADVANCED,
		.unit = REMAPPR_PART_UNIT_MS,
		.min = 4,
		.max = 1020,
		.step = 4,
		.name = "Rest 2 period",
	},
	{
		.id = REMAPPR_SENSOR_RESOLUTION,
		.type = REMAPPR_PART_TYPE_INT,
		.flags = REMAPPR_PART_FLAG_PERSONALITY,
		.unit = REMAPPR_PART_UNIT_CPI,
		.min = 50,
		.max = 26000,
		.step = 50,
		.name = "Resolution",
	},
};

static const struct remappr_part_procedure fx_procedures[] = {
	{
		.id = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION,
		.phases = 2,
		.flags = REMAPPR_PART_PROC_HAS_RESULT,
		.name = "Lift cal",
	},
};

static const struct remappr_part_metric fx_metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_SURFACE_QUALITY, .max = 182},
	{.id = REMAPPR_SENSOR_METRIC_LIFTED, .max = 1},
};

static const struct remappr_part_desc fx_desc = {
	.name = "FAKE3395",
	.cls = REMAPPR_SENSOR_CLASS_POINTER,
	.model_id = 0x3395,
	.settings = fx_settings,
	.setting_count = 5,
	.procedures = fx_procedures,
	.procedure_count = 1,
	.metrics = fx_metrics,
	.metric_count = 2,
};

/* A second sensor with nothing but a name, to page GET_SENSORS. */
static const struct remappr_part_desc fx_bare = {
	.name = "BARE",
	.cls = REMAPPR_SENSOR_CLASS_IMU,
	.model_id = 0x0001,
};

#endif /* TESTS_SENSOR_SETTINGS_FIXTURE_H_ */
