// Pattern check: no GoF pattern (-) — rejected — plain driver API header of a Zephyr input device; the part adapter over it is the Adapter.
/*
 * Remappr analog slider — input driver (drivers/input/slider/remappr_slider.c).
 *
 * One Zephyr input device per `remappr,slider` node: it reads the wiper's ADC
 * channel every read period, maps the raw count over the slider's travel
 * (calibrated ends, inverted or not) to 0..255 and reports each change past
 * the deadband as REMAPPR_SLIDER_ABS_CODE. What a position means is the
 * consumer's (the keyboard's slider bindings, or the node's devicetree
 * `function`); the part adapter (drivers/input/slider/remappr_slider_adapter.c) puts
 * the calls below under the part registry.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SLIDER_INPUT_H_
#define REMAPPR_SLIDER_INPUT_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The input code a slider reports its 0..255 position with. */
#define REMAPPR_SLIDER_ABS_CODE INPUT_ABS_THROTTLE

/** The narrowest travel a calibration sweep may set, as a share of the full
 *  scale (1/8): a sweep shorter than that did not move the slider. */
#define REMAPPR_SLIDER_MIN_SPAN_DIV 8U

/** Read period, in ms (the next read waits for it). */
int remappr_slider_set_period(const struct device *dev, uint16_t period_ms);
uint16_t remappr_slider_period(const struct device *dev);

/** Smallest change (on 0..255) reported. */
int remappr_slider_set_deadband(const struct device *dev, uint8_t deadband);
uint8_t remappr_slider_deadband(const struct device *dev);

/** The calibration's noise floor (0..255 steps, 0 = none): the slider gates
 *  with the larger of it and the deadband setting, which it leaves alone. */
int remappr_slider_set_floor(const struct device *dev, uint8_t floor);
uint8_t remappr_slider_floor(const struct device *dev);

/** Top of the travel reads 0 instead of 255. */
int remappr_slider_set_invert(const struct device *dev, bool invert);
bool remappr_slider_inverted(const struct device *dev);

/** Raw counts @p lo .. @p hi read as the whole travel (lo < hi <= full scale). */
int remappr_slider_set_range(const struct device *dev, uint16_t lo, uint16_t hi);
void remappr_slider_range(const struct device *dev, uint16_t *lo, uint16_t *hi);

/** The ADC's full-scale count (the default top of the travel). */
uint16_t remappr_slider_full_scale(const struct device *dev);

/** The last raw count read. */
uint16_t remappr_slider_raw(const struct device *dev);

/** Calibration sweep: begin it, end it (*@p lo / *@p hi = the ends it saw;
 *  -EAGAIN while it has not travelled the minimum span, the sweep keeps
 *  running), or drop it. The range is not changed here. */
int remappr_slider_sweep_begin(const struct device *dev);
int remappr_slider_sweep_finish(const struct device *dev, uint16_t *lo, uint16_t *hi);
void remappr_slider_sweep_cancel(const struct device *dev);
bool remappr_slider_sweeping(const struct device *dev);

/** Rest capture: begin it, read how far the raw count has wandered since
 *  (-EAGAIN before the first read; it keeps running), or drop it. */
int remappr_slider_rest_begin(const struct device *dev);
int remappr_slider_rest_spread(const struct device *dev, uint16_t *spread);
void remappr_slider_rest_cancel(const struct device *dev);

/** Stop reading (asleep) / read again; a resumed slider reports its position
 *  once even when it did not move. */
void remappr_slider_pause(const struct device *dev);
void remappr_slider_resume(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SLIDER_INPUT_H_ */
