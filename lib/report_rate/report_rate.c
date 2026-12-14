/*
 * Remappr HID report-rate step table + clamp — pure numeric core.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip pure arithmetic clamp/mask over a static table, no GoF abstraction

#include <remappr/report_rate.h>

const uint16_t remappr_report_rate_steps[REMAPPR_REPORT_RATE_STEP_COUNT] = {
	125U, 250U, 500U, 1000U, 2000U, 4000U, 8000U,
};

/* The binding ceiling = the smallest non-zero cap. A cap of 0 means that
 * transport leg is absent (ignore it); when both are 0 there is no ceiling. */
static uint16_t active_ceiling(uint16_t usb_cap_hz, uint16_t radio_cap_hz)
{
	uint16_t ceiling = UINT16_MAX;

	if (usb_cap_hz != 0U && usb_cap_hz < ceiling) {
		ceiling = usb_cap_hz;
	}
	if (radio_cap_hz != 0U && radio_cap_hz < ceiling) {
		ceiling = radio_cap_hz;
	}
	return ceiling;
}

uint16_t remappr_report_rate_clamp(uint16_t desired_hz, uint16_t usb_cap_hz,
				   uint16_t radio_cap_hz)
{
	uint16_t ceiling = active_ceiling(usb_cap_hz, radio_cap_hz);
	uint16_t applied = 0U;

	/* steps[] ascends, so the last qualifying step is the highest one that
	 * is both requested (<= desired) and deliverable (<= ceiling). */
	for (size_t i = 0U; i < REMAPPR_REPORT_RATE_STEP_COUNT; i++) {
		uint16_t step = remappr_report_rate_steps[i];

		if (step <= desired_hz && step <= ceiling) {
			applied = step;
		}
	}
	return applied;
}

uint8_t remappr_report_rate_supported_mask(uint16_t usb_cap_hz,
					   uint16_t radio_cap_hz)
{
	uint16_t ceiling = active_ceiling(usb_cap_hz, radio_cap_hz);
	uint8_t mask = 0U;

	for (size_t i = 0U; i < REMAPPR_REPORT_RATE_STEP_COUNT; i++) {
		if (remappr_report_rate_steps[i] <= ceiling) {
			mask |= (uint8_t)(1U << i);
		}
	}
	return mask;
}

uint32_t remappr_report_rate_wait_us(uint32_t now_us, uint32_t last_us,
				     uint16_t hz)
{
	if (hz == 0U) {
		return 0U;
	}
	uint32_t period = 1000000U / hz;
	uint32_t elapsed = now_us - last_us;

	return elapsed >= period ? 0U : period - elapsed;
}
