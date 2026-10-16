// Pattern check: Facade (Tier 1) — applied — the board's motion-sensor driver behind two calls for mouse_config and mouse_rate.
/*
 * Remappr mouse — the board's motion sensor: hands the DPI in force and the
 * report period to a sensor driver that applies them in hardware. Today that
 * is the PAW3395 (pixart,paw3395); a board without one keeps software scaling.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/logging/log.h>

#include "mouse_sensor.h"

LOG_MODULE_DECLARE(remappr_mouse_cfg, LOG_LEVEL_INF);

#if DT_HAS_COMPAT_STATUS_OKAY(pixart_paw3395)
#include <remappr/paw3395.h>

static const struct device *const sensor = DEVICE_DT_GET_ONE(pixart_paw3395);

bool mouse_sensor_set_cpi(uint32_t cpi)
{
	int err = remappr_paw3395_set_cpi(sensor, cpi);

	if (err != 0) {
		LOG_WRN("Sensor DPI %u not set (%d)", cpi, err);
	}
	return err == 0;
}

void mouse_sensor_set_period_us(uint32_t period_us)
{
	(void)remappr_paw3395_set_period_us(sensor, period_us);
}

#else

bool mouse_sensor_set_cpi(uint32_t cpi)
{
	ARG_UNUSED(cpi);
	return false;
}

void mouse_sensor_set_period_us(uint32_t period_us)
{
	ARG_UNUSED(period_us);
}

#endif
