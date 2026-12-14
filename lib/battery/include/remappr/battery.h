/*
 * Remappr battery telemetry (architecture plan P2 — power / battery).
 *
 * A wireless node has no power story without this: the engine reports a single
 * battery reading {millivolts, state-of-charge, charging} that fans to the
 * 2.4 GHz node directory (DONGLE.LIST_NODES battery byte) and BLE BAS. The
 * state-of-charge curve and the 4-byte telemetry codec are pure C (no kernel,
 * no allocation) so they unit-test on native_sim; the measurement backend
 * (fuel gauge or ADC divider) is devicetree-selected per the universal
 * config-driven mandate — no hardcoded pins.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BATTERY_H_
#define REMAPPR_BATTERY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Sentinel state-of-charge: no gauge present or the read failed. Matches the
 *  DONGLE.LIST_NODES "battery unknown" byte so an un-reported node reads the
 *  same on the wire as one with no battery. */
#define REMAPPR_BATTERY_SOC_UNKNOWN 0xFFU

/** A single battery reading. */
struct remappr_battery_reading {
	uint16_t millivolts;  /**< cell terminal voltage in mV (0 = unknown) */
	uint8_t  soc_percent; /**< 0..100, or REMAPPR_BATTERY_SOC_UNKNOWN */
	bool     charging;    /**< true while a charger is supplying current */
};

/**
 * Estimate state-of-charge (0..100 %) from a cell terminal voltage using a
 * caller-supplied piecewise-linear open-circuit discharge curve. Pure;
 * touches no hardware. The curve is flat {mv, pct} pairs sorted by strictly
 * DESCENDING voltage ([mv0, pct0, mv1, pct1, ...] — the devicetree
 * `ocv-curve` layout, see dts/bindings/remappr,battery.yaml); voltages
 * between breakpoints interpolate linearly, outside the table they clamp to
 * the first/last percentage. A NULL/short (< 2 pairs) curve falls back to
 * the built-in single-cell Li-Po table.
 *
 * @param pairs   flat {mv, pct} breakpoint pairs, descending by voltage.
 * @param n_pairs number of {mv, pct} pairs in @p pairs.
 * @param mv      cell terminal voltage in millivolts.
 * @return state-of-charge, 0..100.
 */
uint8_t remappr_battery_soc_from_table(const uint16_t *pairs, size_t n_pairs,
				       uint16_t mv);

/**
 * Estimate state-of-charge (0..100 %) from a single Li-ion / Li-Po cell
 * terminal voltage using the built-in default discharge curve (the
 * no-config fallback of remappr_battery_soc_from_table()). Pure; touches no
 * hardware. Voltages at or above full clamp to 100, at or below empty clamp
 * to 0.
 *
 * @param mv cell terminal voltage in millivolts.
 * @return state-of-charge, 0..100.
 */
uint8_t remappr_battery_soc_from_mv(uint16_t mv);

/** Battery telemetry frame: [0]=soc_percent, [1]=flags, [2..3]=millivolts LE. */
#define REMAPPR_BATTERY_FRAME_LEN     4U
/** flags bit0: the cell is charging. */
#define REMAPPR_BATTERY_FLAG_CHARGING (1U << 0)

/**
 * Encode a reading into the 4-byte telemetry frame (little-endian).
 * @return REMAPPR_BATTERY_FRAME_LEN, or -EINVAL on a NULL arg, -ENOSPC if
 *         @p cap is too small.
 */
int remappr_battery_frame_encode(const struct remappr_battery_reading *r,
				 uint8_t *buf, size_t cap);

/**
 * Decode a 4-byte telemetry frame into a reading.
 * @return REMAPPR_BATTERY_FRAME_LEN, or -EINVAL on a NULL arg / short input.
 */
int remappr_battery_frame_decode(const uint8_t *buf, size_t len,
				 struct remappr_battery_reading *out);

/* ---- low battery and when to show it (pure) -------------------------------- */

/** A battery that went low counts as low until it is this many percent above
 *  the threshold (or charging), so a level hovering at the line does not
 *  flap. */
#define REMAPPR_BATTERY_LOW_HYST_PCT 3U
/** While low (and allowed to), the device shows its charge again this often. */
#define REMAPPR_BATTERY_LOW_REMIND_MS (10U * 60U * 1000U)

/** Low-battery tracking between readings. Zero-initialise. */
struct remappr_battery_watch {
	bool low;
	uint32_t shown_ms; /**< when the low warning was last shown */
};

/**
 * Feed reading @p r at @p now_ms. Low: the charge is at or below @p low_pct
 * and the cell is not charging; it stays low until REMAPPR_BATTERY_LOW_HYST_PCT
 * above. An unknown charge changes nothing.
 * @param show_mode REMAPPR_SENSOR_BATTERY_SHOW_* (only _LOW warns by itself).
 * @return true when the device should show its charge now: it just went low,
 *         or is still low and REMAPPR_BATTERY_LOW_REMIND_MS have passed.
 */
bool remappr_battery_watch_update(struct remappr_battery_watch *w,
				  const struct remappr_battery_reading *r, uint8_t low_pct,
				  uint8_t show_mode, uint32_t now_ms);

/**
 * Sample the devicetree-selected battery source (fuel gauge or ADC divider)
 * into @p out. With no source (no remappr,battery node, or one with neither
 * io-channels nor fuel-gauge) @p out is set to unknown and -ENOTSUP is returned. The state-of-charge is
 * filled from remappr_battery_soc_from_mv() when the backend yields only a
 * voltage.
 *
 * @return 0 on success, or a negative errno (out set to unknown on failure).
 */
int remappr_battery_read(struct remappr_battery_reading *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BATTERY_H_ */
