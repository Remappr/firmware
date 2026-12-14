/*
 * Remappr HID report-rate step table + clamp (spec §7.4 report-rate ceiling).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 *
 * The one app-facing radio/USB constraint: a desired report rate must be
 * clamped to min(USB cap, radio cap) and snapped to a rate the transports can
 * actually deliver. This is the PURE numeric core (no kernel deps, native_sim
 * unit-tested) shared by the GET_RATE_LIMITS / SET_REPORT_RATE control verbs
 * (COMMON namespace) and any per-board glue that retunes the real transports.
 */
// pattern-check: skip pure report-rate helper API (step table + 2 fns), no GoF abstraction
#ifndef REMAPPR_REPORT_RATE_H_
#define REMAPPR_REPORT_RATE_H_

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard HID report-rate steps in Hz, ascending. Index i is the bit position
 * in the GET_RATE_LIMITS supported_mask; SET_REPORT_RATE snaps a desired rate
 * DOWN to one of these. 125/250/500/1000 cover USB-FS keyboards; 2000/4000/8000
 * are HS-USB (a pointer concern, e.g. STM32U5A5). */
#define REMAPPR_REPORT_RATE_STEP_COUNT 7
extern const uint16_t remappr_report_rate_steps[REMAPPR_REPORT_RATE_STEP_COUNT];

/**
 * Clamp @p desired_hz to the highest step in remappr_report_rate_steps[] that is
 * <= @p desired_hz AND <= every non-zero cap. A cap of 0 means "that transport
 * leg is absent" and is ignored; when both caps are 0 there is no ceiling and
 * only @p desired_hz bounds the result.
 *
 * @return the applied rate (Hz), or 0 when no step qualifies (e.g. @p desired_hz
 *         is below the lowest step, or a cap is) — the caller maps 0 to ERR_ARG.
 */
uint16_t remappr_report_rate_clamp(uint16_t desired_hz, uint16_t usb_cap_hz,
				   uint16_t radio_cap_hz);

/**
 * Build the GET_RATE_LIMITS supported_mask: bit i is set when step i is
 * deliverable, i.e. <= every non-zero cap (see remappr_report_rate_clamp for the
 * 0-cap rule). Tells the app which rates to offer in its selector.
 */
uint8_t remappr_report_rate_supported_mask(uint16_t usb_cap_hz,
					   uint16_t radio_cap_hz);

/**
 * Pace a report stream to @p hz: how long (µs) until the next report may go,
 * given the last one went at @p last_us and the time is @p now_us. 0 = send now.
 * @p hz 0 means unpaced (always 0). Times are a free-running u32 µs clock; the
 * difference is modular, so a wrap between the two is fine (an idle longer than
 * ~71 min may cost one wait of at most a period).
 */
uint32_t remappr_report_rate_wait_us(uint32_t now_us, uint32_t last_us,
				     uint16_t hz);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_REPORT_RATE_H_ */
