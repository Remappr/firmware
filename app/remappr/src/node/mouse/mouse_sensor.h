/*
 * Remappr mouse — the board's motion sensor, where it takes resolution and
 * read pace in hardware (docs/plans/sensor-settings-plan.md §6): through the generic
 * sensor registry, whatever the part. Without such a sensor every call does
 * nothing and the report loop scales in software as before.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip Facade extended — three-call header over the generic sensor registry

#ifndef REMAPPR_MOUSE_SENSOR_H_
#define REMAPPR_MOUSE_SENSOR_H_

#include <stdbool.h>
#include <stdint.h>

/** A DPI range: min..max in steps of step. */
struct mouse_dpi_range {
	uint16_t min;
	uint16_t max;
	uint16_t step;
};

/** Run the sensor at @p cpi. True when the sensor took it, so the report loop
 *  must not scale again; false when there is no such sensor. */
bool mouse_sensor_set_cpi(uint32_t cpi);

/** Read the sensor at most once per @p period_us (the report period). */
void mouse_sensor_set_period_us(uint32_t period_us);

/** The DPI range the sensor takes in hardware into *@p out; false (and @p out
 *  untouched) when there is none, so the board's remappr,mouse range applies. */
bool mouse_sensor_dpi_range(struct mouse_dpi_range *out);

#endif /* REMAPPR_MOUSE_SENSOR_H_ */
