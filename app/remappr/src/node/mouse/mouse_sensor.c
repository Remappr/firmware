// Pattern check: Facade (Tier 1) — extended — the mouse's three calls over its motion sensor, now through the generic sensor registry instead of one part's driver.
/*
 * Remappr mouse — the board's motion sensor, through the generic sensor
 * registry (docs/plans/sensor-settings-plan.md §0, §6): the pointer sensor that
 * lists RESOLUTION takes the DPI in hardware, and its range is the DPI range;
 * the one that lists READ_PERIOD reads at the report pace. No part is named:
 * a board without such a sensor keeps software scaling and the
 * remappr,mouse node's range.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "mouse_sensor.h"

LOG_MODULE_DECLARE(remappr_mouse_cfg, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>

/* The pointer sensor that has setting @p id, and the setting; NULL when none. */
static const struct remappr_part_setting *pointer(uint8_t id, int *index)
{
	*index = remappr_part_find(REMAPPR_SENSOR_CLASS_POINTER, id);
	if (*index < 0) {
		return NULL;
	}
	return remappr_part_setting_find(remappr_part_at((uint8_t)*index)->desc, id);
}

bool mouse_sensor_set_cpi(uint32_t cpi)
{
	int index;
	int32_t applied = 0;

	if (pointer(REMAPPR_SENSOR_RESOLUTION, &index) == NULL) {
		return false;
	}

	const int err = remappr_part_set((uint8_t)index, REMAPPR_SENSOR_RESOLUTION,
					   (int32_t)cpi, &applied);

	if (err != 0) {
		LOG_WRN("Sensor DPI %u not set (%d)", cpi, err);
	}
	return err == 0;
}

void mouse_sensor_set_period_us(uint32_t period_us)
{
	int index;
	int32_t applied = 0;

	if (pointer(REMAPPR_SENSOR_READ_PERIOD, &index) == NULL) {
		return;
	}

	const int err = remappr_part_set((uint8_t)index, REMAPPR_SENSOR_READ_PERIOD,
					   (int32_t)period_us, &applied);

	if (err != 0) {
		LOG_WRN("Sensor read period %u us not set (%d)", period_us, err);
	}
}

bool mouse_sensor_dpi_range(struct mouse_dpi_range *out)
{
	int index;
	const struct remappr_part_setting *s = pointer(REMAPPR_SENSOR_RESOLUTION, &index);

	if (s == NULL) {
		return false;
	}
	*out = (struct mouse_dpi_range){
		.min = (uint16_t)MIN(s->min, UINT16_MAX),
		.max = (uint16_t)MIN(s->max, UINT16_MAX),
		.step = (uint16_t)MIN(s->step, UINT16_MAX),
	};
	return true;
}

#else /* !CONFIG_REMAPPR_PART */

bool mouse_sensor_set_cpi(uint32_t cpi)
{
	ARG_UNUSED(cpi);
	return false;
}

void mouse_sensor_set_period_us(uint32_t period_us)
{
	ARG_UNUSED(period_us);
}

bool mouse_sensor_dpi_range(struct mouse_dpi_range *out)
{
	ARG_UNUSED(out);
	return false;
}

#endif /* CONFIG_REMAPPR_PART */
