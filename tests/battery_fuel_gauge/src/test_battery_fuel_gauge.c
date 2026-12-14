/*
 * A battery declared only in the devicetree, measured by a fuel gauge: the
 * remappr,battery node's fuel-gauge phandle turns the battery on and picks the
 * fuel-gauge backend (no Kconfig lines), and remappr_battery_read() takes the
 * gauge's state of charge and voltage.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/emul_fuel_gauge.h>
#include <zephyr/ztest.h>

#include <remappr/battery.h>

BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_BATTERY), "the node turns the battery on");
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_BATTERY_SOURCE_FUEL_GAUGE),
	     "fuel-gauge picks the fuel-gauge backend");
BUILD_ASSERT(!IS_ENABLED(CONFIG_REMAPPR_BATTERY_SOURCE_ADC), "and not the ADC one");
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_BATTERY_SVC), "the service follows the source");

static const struct emul *const gauge = EMUL_DT_GET(DT_NODELABEL(gauge));

ZTEST(battery_fuel_gauge, test_reads_the_gauge)
{
	struct remappr_battery_reading r;

	/* 3.9 V, discharging at 100 mA (the emulator refuses 0 A). */
	zassert_ok(emul_fuel_gauge_set_battery_charging(gauge, 3900000, -100000));
	zassert_ok(remappr_battery_read(&r));
	zassert_equal(r.millivolts, 3900);
	/* The SBS emulator answers every SoC register with 1 (%): the gauge's own
	 * state of charge wins over the voltage curve. */
	zassert_equal(r.soc_percent, 1);
}

ZTEST_SUITE(battery_fuel_gauge, NULL, NULL, NULL, NULL, NULL);
