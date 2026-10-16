/*
 * Remappr mouse — the board's motion sensor, where it takes resolution and
 * read pace in hardware (docs/paw3395-driver-plan.md). Without such a sensor
 * both calls do nothing and the report loop scales in software as before.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// pattern-check: skip Facade extended — two-call header over the board sensor driver

#ifndef REMAPPR_MOUSE_SENSOR_H_
#define REMAPPR_MOUSE_SENSOR_H_

#include <stdbool.h>
#include <stdint.h>

/** Run the sensor at @p cpi. True when the sensor took it, so the report loop
 *  must not scale again; false when there is no such sensor. */
bool mouse_sensor_set_cpi(uint32_t cpi);

/** Read the sensor at most once per @p period_us (the report period). */
void mouse_sensor_set_period_us(uint32_t period_us);

#endif /* REMAPPR_MOUSE_SENSOR_H_ */
