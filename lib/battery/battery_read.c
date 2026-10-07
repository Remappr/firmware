/*
 * Remappr battery measurement backend (P2). Devicetree-selected per the
 * universal config-driven mandate — no hardcoded pins. The state-of-charge
 * curve and telemetry codec are pure C in battery.c; this file only samples
 * hardware, so it is the bench-gated half (CI builds the SOURCE_NONE default).
 *
 *   CONFIG_REMAPPR_BATTERY_SOURCE_FUEL_GAUGE  chosen `remappr,fuel-gauge` dev
 *   CONFIG_REMAPPR_BATTERY_SOURCE_ADC         chosen `remappr,battery-adc`
 *                                             io-channel + divider DT props
 *   CONFIG_REMAPPR_BATTERY_SOURCE_NONE        no source (returns -ENOTSUP)
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/battery.h>

#include <errno.h>

static void battery_set_unknown(struct remappr_battery_reading *out)
{
	out->millivolts = 0U;
	out->soc_percent = REMAPPR_BATTERY_SOC_UNKNOWN;
	out->charging = false;
}

#if defined(CONFIG_REMAPPR_BATTERY_SOURCE_FUEL_GAUGE) || \
	defined(CONFIG_REMAPPR_BATTERY_SOURCE_ADC)

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

/* Cell chemistry from the optional `remappr,battery` node (`ocv-curve`, flat
 * <mv pct> pairs — dts/bindings/remappr,battery.yaml): a board that declares
 * its cell gets its own discharge curve; the built-in single-cell Li-Po table
 * is only the no-config fallback (universal config-driven mandate). */
#if DT_HAS_COMPAT_STATUS_OKAY(remappr_battery) &&                             \
	DT_NODE_HAS_PROP(DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_battery),      \
			 ocv_curve)
static const uint16_t batt_ocv_curve[] =
	DT_PROP(DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_battery), ocv_curve);
BUILD_ASSERT(ARRAY_SIZE(batt_ocv_curve) >= 4U &&
		     (ARRAY_SIZE(batt_ocv_curve) % 2U) == 0U,
	     "ocv-curve must be at least two flat <mv pct> pairs");

static uint8_t battery_soc(uint16_t mv)
{
	return remappr_battery_soc_from_table(
		batt_ocv_curve, ARRAY_SIZE(batt_ocv_curve) / 2U, mv);
}
#else
static uint8_t battery_soc(uint16_t mv)
{
	return remappr_battery_soc_from_mv(mv);
}
#endif

#endif /* fuel-gauge or ADC source */

#if defined(CONFIG_REMAPPR_BATTERY_SOURCE_FUEL_GAUGE)

#include <zephyr/device.h>
#include <zephyr/drivers/fuel_gauge.h>
#include <zephyr/sys/util.h>

static const struct device *const fuel_gauge =
	DEVICE_DT_GET(DT_CHOSEN(remappr_fuel_gauge));

int remappr_battery_read(struct remappr_battery_reading *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	battery_set_unknown(out);

	if (!device_is_ready(fuel_gauge)) {
		return -ENODEV;
	}

	union fuel_gauge_prop_val soc;
	union fuel_gauge_prop_val volt;
	int err;

	err = fuel_gauge_get_prop(fuel_gauge,
				  FUEL_GAUGE_RELATIVE_STATE_OF_CHARGE, &soc);
	if (err == 0) {
		out->soc_percent = (uint8_t)MIN(soc.relative_state_of_charge,
						(uint8_t)100);
	}
	err = fuel_gauge_get_prop(fuel_gauge, FUEL_GAUGE_VOLTAGE, &volt);
	if (err == 0) {
		/* Driver reports microvolts; the wire carries millivolts. */
		out->millivolts = (uint16_t)(volt.voltage / 1000);
		if (out->soc_percent == REMAPPR_BATTERY_SOC_UNKNOWN) {
			out->soc_percent = battery_soc(out->millivolts);
		}
	}
	return (out->soc_percent == REMAPPR_BATTERY_SOC_UNKNOWN) ? -EIO : 0;
}

#elif defined(CONFIG_REMAPPR_BATTERY_SOURCE_ADC)

#include <zephyr/drivers/adc.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/atomic.h>

#define BATT_NODE DT_CHOSEN(remappr_battery_adc)

static const struct adc_dt_spec batt_adc = ADC_DT_SPEC_GET(BATT_NODE);

/* The channel must be configured once before the first read (an unconfigured
 * SAADC channel fails every read). Done lazily — readers run on several threads
 * (run loop, radio link, control) and none owns an init hook. A duplicate setup
 * from a racing first read is harmless; a failed one is retried next read. */
static atomic_t batt_adc_ready;

static int batt_adc_prepare(void)
{
	if (atomic_get(&batt_adc_ready) != 0) {
		return 0;
	}

	int err = adc_channel_setup_dt(&batt_adc);

	if (err == 0) {
		atomic_set(&batt_adc_ready, 1);
	}
	return err;
}

/* Resistor-divider scale: Vcell = Vadc * full_ohms / output_ohms. Defaults to
 * 2:1 (the common single-cell halving divider) when the DT omits the values. */
#define BATT_FULL_OHMS   DT_PROP_OR(BATT_NODE, full_ohms, 2U)
#define BATT_OUTPUT_OHMS DT_PROP_OR(BATT_NODE, output_ohms, 1U)

int remappr_battery_read(struct remappr_battery_reading *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	battery_set_unknown(out);

	if (!adc_is_ready_dt(&batt_adc)) {
		return -ENODEV;
	}

	int err = batt_adc_prepare();

	if (err != 0) {
		return err;
	}

	int16_t raw;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
	};

	(void)adc_sequence_init_dt(&batt_adc, &seq);
	err = adc_read_dt(&batt_adc, &seq);
	if (err != 0) {
		return err;
	}

	int32_t mv = raw;

	err = adc_raw_to_millivolts_dt(&batt_adc, &mv);
	if (err != 0) {
		return err;
	}
	/* Undo the resistor divider to recover the cell voltage. 64-bit: the props
	 * are real ohm values (voltage-divider convention), so mV x full-ohms passes
	 * INT32_MAX for ordinary dividers (3000 mV x 2.8 MOhm is ~8.4e9). */
	mv = (int32_t)(((int64_t)mv * (int64_t)BATT_FULL_OHMS) /
		       (int64_t)BATT_OUTPUT_OHMS);
	if (mv < 0) {
		mv = 0;
	}
	out->millivolts = (uint16_t)mv;
	out->soc_percent = battery_soc(out->millivolts);
	return 0;
}

#else /* CONFIG_REMAPPR_BATTERY_SOURCE_NONE */

int remappr_battery_read(struct remappr_battery_reading *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	battery_set_unknown(out);
	return -ENOTSUP;
}

#endif
