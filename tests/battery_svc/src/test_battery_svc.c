/*
 * Battery service (sleep / wake phase 3) end to end on native_sim: the sampler
 * reads an emulated ADC behind a 2:1 divider and a charger pin, hands every
 * reading to the listeners, warns when the charge gets low, shows it on
 * demand, and serves the battery part (settings + metrics).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/battery_svc.h>
#include <remappr/part_registry.h>

#define PIN_CHG 3
#define SETTLE  K_MSEC(50)

static const struct device *const adc = DEVICE_DT_GET(DT_NODELABEL(adc_emul));
static const struct device *const gpio = DEVICE_DT_GET(DT_NODELABEL(gpio0));

static atomic_t readings;
static atomic_t shows;
static atomic_t shown_low;

static void on_reading(const struct remappr_battery_reading *r)
{
	ARG_UNUSED(r);
	atomic_inc(&readings);
}

static void on_show(const struct remappr_battery_reading *r, bool low, uint32_t ms)
{
	ARG_UNUSED(r);
	ARG_UNUSED(ms);
	atomic_inc(&shows);
	atomic_set(&shown_low, low ? 1 : 0);
}

REMAPPR_BATTERY_LISTENER_DEFINE(test_listener, .reading = on_reading, .show = on_show);

/* The cell at @p cell_mv (the ADC sees half of it). */
static void cell(uint32_t cell_mv, bool charging)
{
	zassert_ok(adc_emul_const_value_set(adc, 0, cell_mv / 2U));
	zassert_ok(gpio_emul_input_set(gpio, PIN_CHG, charging ? 1 : 0));
	remappr_battery_svc_sample();
	k_sleep(SETTLE);
}

static const struct remappr_part *battery_part(void)
{
	const int i = remappr_part_find(REMAPPR_SENSOR_CLASS_BATTERY, REMAPPR_SENSOR_BATTERY_LOW_PCT);

	zassert_true(i >= 0, "the battery must be a part");
	return remappr_part_at((uint8_t)i);
}

static void set(uint8_t id, int32_t value)
{
	const struct remappr_part *p = battery_part();
	int32_t applied;

	zassert_ok(p->api->set(p->dev, 0U, id, value, &applied));
	k_sleep(SETTLE);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	set(REMAPPR_SENSOR_BATTERY_SHOW, REMAPPR_SENSOR_BATTERY_SHOW_LOW);
	set(REMAPPR_SENSOR_BATTERY_LOW_PCT, 15);
	cell(4000U, false);
	atomic_clear(&readings);
	atomic_clear(&shows);
}

ZTEST(battery_svc, test_reads_divider_and_notifies)
{
	struct remappr_battery_reading r;

	cell(3820U, false);
	zassert_ok(remappr_battery_svc_get(&r));
	zassert_within(r.millivolts, 3820, 4, "2:1 divider undone (%u mV)", r.millivolts);
	zassert_within(r.soc_percent, 50, 1, "Li-Po curve (%u %%)", r.soc_percent);
	zassert_false(r.charging);
	zassert_true(atomic_get(&readings) >= 1, "every reading reaches the listeners");
	zassert_equal(atomic_get(&shows), 0, "a healthy battery shows nothing by itself");
}

ZTEST(battery_svc, test_charging_pin)
{
	struct remappr_battery_reading r;

	zassert_ok(gpio_emul_input_set(gpio, PIN_CHG, 1));
	k_sleep(SETTLE); /* the pin edge alone takes a new reading */
	zassert_ok(remappr_battery_svc_get(&r));
	zassert_true(r.charging, "the charger pin marks the reading charging");
}

ZTEST(battery_svc, test_low_warns_once_then_charging_clears)
{
	cell(3500U, false);
	zassert_true(remappr_battery_svc_low());
	zassert_equal(atomic_get(&shows), 1, "going low shows the charge");
	zassert_equal(atomic_get(&shown_low), 1);

	cell(3500U, false);
	zassert_equal(atomic_get(&shows), 1, "no repeat inside the reminder period");

	cell(3500U, true);
	zassert_false(remappr_battery_svc_low(), "charging is never low");
}

ZTEST(battery_svc, test_show_on_demand_and_never)
{
	remappr_battery_svc_show();
	k_sleep(SETTLE);
	zassert_equal(atomic_get(&shows), 1, "the show-battery key shows it");
	zassert_equal(atomic_get(&shown_low), 0);

	set(REMAPPR_SENSOR_BATTERY_SHOW, REMAPPR_SENSOR_BATTERY_SHOW_NEVER);
	remappr_battery_svc_show();
	cell(3500U, false);
	zassert_equal(atomic_get(&shows), 1, "never: neither the key nor the low warning");
}

ZTEST(battery_svc, test_part_settings_and_metrics)
{
	const struct remappr_part *p = battery_part();
	int32_t v[3];

	zassert_ok(p->api->get(p->dev, 0U, REMAPPR_SENSOR_BATTERY_REPORT_MS, &v[0]));
	zassert_equal(v[0], CONFIG_REMAPPR_BATTERY_REPORT_MS);
	zassert_equal(p->desc->metric_count, 3U);

	cell(4200U, true);
	zassert_ok(p->api->metrics(p->dev, 0U, v));
	zassert_equal(v[0], 100, "level");
	zassert_within(v[1], 4200, 4, "millivolts");
	zassert_equal(v[2], 1, "charging");
}

ZTEST_SUITE(battery_svc, NULL, NULL, before, NULL, NULL);
