/*
 * Remappr battery state-of-charge curve + telemetry codec (P2). Pure C,
 * little-endian, fully bounds-checked. See include/remappr/battery.h. The
 * devicetree measurement backend is battery_read.c.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/battery.h>

#include <errno.h>

/*
 * Open-circuit voltage -> state-of-charge breakpoints for a single Li-ion /
 * Li-Po cell, descending by voltage. Values between breakpoints interpolate
 * linearly; outside the table they clamp to 100 / 0. The knee near 3.7 V (the
 * long discharge plateau) is sampled finely so the reported percentage tracks
 * usable capacity rather than the near-flat voltage.
 */
static const struct {
	uint16_t mv;
	uint8_t  pct;
} soc_curve[] = {
	{4200, 100}, {4100, 90}, {4000, 80}, {3920, 70}, {3870, 60},
	{3820, 50},  {3790, 40}, {3770, 30}, {3730, 20}, {3680, 10},
	{3500, 5},   {3300, 0},
};

uint8_t remappr_battery_soc_from_mv(uint16_t mv)
{
	const size_t n = sizeof(soc_curve) / sizeof(soc_curve[0]);

	if (mv >= soc_curve[0].mv) {
		return 100U;
	}
	if (mv <= soc_curve[n - 1U].mv) {
		return 0U;
	}
	/* Find the segment [hi, lo] straddling mv (hi.mv > mv >= lo.mv) and
	 * interpolate the percentage. Both endpoints are within the table, so
	 * the division denominator is always non-zero. */
	for (size_t i = 1U; i < n; i++) {
		if (mv >= soc_curve[i].mv) {
			uint16_t hi_mv = soc_curve[i - 1U].mv;
			uint16_t lo_mv = soc_curve[i].mv;
			uint8_t  hi_pct = soc_curve[i - 1U].pct;
			uint8_t  lo_pct = soc_curve[i].pct;
			uint32_t span_mv = (uint32_t)(hi_mv - lo_mv);
			uint32_t span_pct = (uint32_t)(hi_pct - lo_pct);

			return (uint8_t)(lo_pct +
					 ((uint32_t)(mv - lo_mv) * span_pct +
					  span_mv / 2U) /
						 span_mv);
		}
	}
	return 0U; /* unreachable: the clamp above covers mv <= last.mv */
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
