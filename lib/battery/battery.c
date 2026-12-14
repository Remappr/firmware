/*
 * Remappr battery state-of-charge curve + telemetry codec (P2). Pure C,
 * little-endian, fully bounds-checked. See lib/battery/include/remappr/battery.h. The
 * devicetree measurement backend is battery_read.c.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/battery.h>

#include <errno.h>

#include <dt-bindings/remappr/sensor.h>

/*
 * Default open-circuit voltage -> state-of-charge breakpoints for a single
 * Li-ion / Li-Po cell, as flat {mv, pct} pairs descending by voltage (the
 * same layout a board's `ocv-curve` devicetree property carries, per the
 * universal config-driven mandate). Values between breakpoints interpolate
 * linearly; outside the table they clamp to the first/last percentage. The
 * knee near 3.7 V (the long discharge plateau) is sampled finely so the
 * reported percentage tracks usable capacity rather than the near-flat
 * voltage.
 */
static const uint16_t default_curve[] = {
	4200, 100, 4100, 90, 4000, 80, 3920, 70, 3870, 60,
	3820, 50,  3790, 40, 3770, 30, 3730, 20, 3680, 10,
	3500, 5,   3300, 0,
};
#define DEFAULT_CURVE_PAIRS \
	(sizeof(default_curve) / sizeof(default_curve[0]) / 2U)

static uint16_t pair_mv(const uint16_t *pairs, size_t i)
{
	return pairs[i * 2U];
}

static uint8_t pair_pct(const uint16_t *pairs, size_t i)
{
	return (uint8_t)pairs[i * 2U + 1U];
}

uint8_t remappr_battery_soc_from_table(const uint16_t *pairs, size_t n_pairs,
				       uint16_t mv)
{
	if (pairs == NULL || n_pairs < 2U) {
		pairs = default_curve;
		n_pairs = DEFAULT_CURVE_PAIRS;
	}

	if (mv >= pair_mv(pairs, 0)) {
		return pair_pct(pairs, 0);
	}
	if (mv <= pair_mv(pairs, n_pairs - 1U)) {
		return pair_pct(pairs, n_pairs - 1U);
	}
	/* Find the segment [hi, lo] straddling mv (hi.mv > mv >= lo.mv) and
	 * interpolate the percentage. Both endpoints are within the table, so
	 * the division denominator is always non-zero for a strictly
	 * descending curve. */
	for (size_t i = 1U; i < n_pairs; i++) {
		if (mv >= pair_mv(pairs, i)) {
			uint16_t hi_mv = pair_mv(pairs, i - 1U);
			uint16_t lo_mv = pair_mv(pairs, i);
			uint8_t  hi_pct = pair_pct(pairs, i - 1U);
			uint8_t  lo_pct = pair_pct(pairs, i);
			uint32_t span_mv = (uint32_t)(hi_mv - lo_mv);
			uint32_t span_pct = (uint32_t)(hi_pct - lo_pct);

			return (uint8_t)(lo_pct +
					 ((uint32_t)(mv - lo_mv) * span_pct +
					  span_mv / 2U) /
						 span_mv);
		}
	}
	return pair_pct(pairs, n_pairs - 1U); /* unreachable: clamped above */
}

uint8_t remappr_battery_soc_from_mv(uint16_t mv)
{
	return remappr_battery_soc_from_table(default_curve,
					      DEFAULT_CURVE_PAIRS, mv);
}

int remappr_battery_frame_encode(const struct remappr_battery_reading *r,
				 uint8_t *buf, size_t cap)
{
	if (r == NULL || buf == NULL) {
		return -EINVAL;
	}
	if (cap < REMAPPR_BATTERY_FRAME_LEN) {
		return -ENOSPC;
	}
	buf[0] = r->soc_percent;
	buf[1] = r->charging ? REMAPPR_BATTERY_FLAG_CHARGING : 0U;
	buf[2] = (uint8_t)(r->millivolts & 0xFFU);
	buf[3] = (uint8_t)((r->millivolts >> 8) & 0xFFU);
	return (int)REMAPPR_BATTERY_FRAME_LEN;
}

int remappr_battery_frame_decode(const uint8_t *buf, size_t len,
				 struct remappr_battery_reading *out)
{
	if (buf == NULL || out == NULL) {
		return -EINVAL;
	}
	if (len < REMAPPR_BATTERY_FRAME_LEN) {
		return -EINVAL;
	}
	out->soc_percent = buf[0];
	out->charging = (buf[1] & REMAPPR_BATTERY_FLAG_CHARGING) != 0U;
	out->millivolts =
		(uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
	return (int)REMAPPR_BATTERY_FRAME_LEN;
}

bool remappr_battery_watch_update(struct remappr_battery_watch *w,
				  const struct remappr_battery_reading *r, uint8_t low_pct,
				  uint8_t show_mode, uint32_t now_ms)
{
	if (r->soc_percent > 100U) {
		return false; /* unknown: keep what we had */
	}

	const bool was_low = w->low;

	if (r->charging || r->soc_percent >= (uint32_t)low_pct + REMAPPR_BATTERY_LOW_HYST_PCT) {
		w->low = false;
	} else if (r->soc_percent <= low_pct) {
		w->low = true;
	}
	if (!w->low || show_mode != REMAPPR_SENSOR_BATTERY_SHOW_LOW) {
		return false;
	}
	if (was_low && (uint32_t)(now_ms - w->shown_ms) < REMAPPR_BATTERY_LOW_REMIND_MS) {
		return false;
	}
	w->shown_ms = now_ms;
	return true;
}
