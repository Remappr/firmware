// Pattern check: Adapter (Tier 1) — extended — registers the status LED service under the part registry, as drivers/input/qdec/remappr_qdec_adapter.c does for gpio-qdec.
/*
 * Status LEDs as one part: a channel per `remappr,status-led` node, each with
 * its own "In sleep" setting. A GPIO LED cannot dim, so the options are off
 * (the default) and on; asleep, the LEDs set to off are held dark
 * (remappr_status_led_hold_dark) and the service tick stops once all are.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <remappr/part_registry.h>
#include <remappr/power.h>
#include <remappr/status_led.h>

#define STATUS_LED_N DT_NUM_INST_STATUS_OKAY(remappr_status_led)

BUILD_ASSERT(STATUS_LED_N <= CONFIG_REMAPPR_PART_CHANNELS_MAX,
	     "more remappr,status-led nodes than CONFIG_REMAPPR_PART_CHANNELS_MAX");
BUILD_ASSERT(STATUS_LED_N <= 32, "the hold mask is 32 bits");

static const struct remappr_part_setting status_led_settings[] = {
	REMAPPR_PART_SETTING_SLEEP_ON_OFF(REMAPPR_PART_FLAG_PER_CHANNEL),
};
REMAPPR_PART_SETTINGS_FIT(status_led_settings);

static const struct remappr_part_desc status_led_desc = {
	.name = "Status LEDs",
	.cls = REMAPPR_SENSOR_CLASS_LED,
	.channels = STATUS_LED_N,
	.settings = status_led_settings,
	.setting_count = ARRAY_SIZE(status_led_settings),
};

/* SLEEP_MODE per LED: 0 = REMAPPR_SENSOR_SLEEP_OFF, the default. */
static uint8_t status_led_mode[STATUS_LED_N];
static enum remappr_power_level status_led_level = REMAPPR_POWER_ACTIVE;

static void status_led_part_apply(void)
{
	uint32_t mask = 0U;

	for (uint8_t i = 0; i < STATUS_LED_N; i++) {
		if (remappr_power_output_pct(status_led_level, status_led_mode[i], 0U) == 0U) {
			mask |= BIT(i);
		}
	}
	remappr_status_led_hold_dark(mask);
}

/* The settings live here, not in a device: the part is up from boot. */
static bool status_led_part_ready(const struct device *dev)
{
	ARG_UNUSED(dev);
	return true;
}

static int status_led_part_get(const struct device *dev, uint8_t ch, uint8_t id,
			       int32_t *value)
{
	ARG_UNUSED(dev);

	if (id != REMAPPR_SENSOR_SLEEP_MODE || ch >= STATUS_LED_N) {
		return -EINVAL;
	}
	*value = status_led_mode[ch];
	return 0;
}

static int status_led_part_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,
			       int32_t *applied)
{
	ARG_UNUSED(dev);

	if (id != REMAPPR_SENSOR_SLEEP_MODE || ch >= STATUS_LED_N) {
		return -EINVAL;
	}
	status_led_mode[ch] = (uint8_t)value;
	*applied = value;
	status_led_part_apply();
	return 0;
}

static int status_led_part_power(const struct device *dev, enum remappr_power_level level)
{
	ARG_UNUSED(dev);
	status_led_level = level;
	status_led_part_apply();
	return 0;
}

static const struct remappr_part_api status_led_part_api = {
	.ready = status_led_part_ready,
	.get = status_led_part_get,
	.set = status_led_part_set,
	.power = status_led_part_power,
};

/* The LEDs are GPIOs named by the nodes, not a device of their own. */
REMAPPR_PART_DEFINE(status_led_part, .desc = &status_led_desc, .dev = NULL,
		    .api = &status_led_part_api);
