// Pattern check: no GoF pattern (-) — rejected — module-function header over the analog-axis part adapter; the Adapter itself is remappr_part_api.
/*
 * Remappr analog axes as a part (docs/protocols/part-wire-v1.md §3/§4): every
 * analog-axis devicetree node is one AXES part (class ANALOG), its children
 * the part's channels. The part owns what belongs to the hardware: each
 * channel's calibration (the AXIS_CALIBRATION procedure, kept per unit), noise
 * filter, invert, radial pairing, response curve and deadzones (PER_CHANNEL
 * settings). A personality only feeds it the raw samples and reads each
 * channel's shaped value; what a channel means (a report axis) stays the
 * personality's.
 *
 * Channels are numbered across every AXES part in devicetree order as
 * "inputs" (input = the part's first input + channel), so a personality that
 * owns all of them can count them as one list. A radial stick pairs inputs 2n
 * and 2n + 1 of one part.
 *
 * Call everything from the thread that serves the control plane (the
 * personality's loop), as the part subsystem does.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PART_AXES_H_
#define REMAPPR_PART_AXES_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>

#include <remappr/joystick.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Inputs every AXES part has together. */
uint8_t remappr_axes_count(void);

/** The part index and channel of input @p input. @return 0 or -ENOENT. */
int remappr_axes_locate(uint8_t input, uint8_t *part, uint8_t *ch);

/** A raw sample @p value of the axis @p dev reports as @p abs_code: through
 *  the noise filter, into a calibration capture in progress.
 *  @return the input it is, or -1 for an axis no AXES part has. */
int remappr_axes_feed(const struct device *dev, uint16_t abs_code, int32_t value);

/** The last raw count of input @p input (before the noise filter). */
int16_t remappr_axes_raw(uint8_t input);

/** Input @p input through its calibration, deadzones, curve and invert
 *  (-32767..32767); a radial stick's two inputs are shaped together. */
int16_t remappr_axes_value(uint8_t input);

/** remappr_axes_value() of input @p input and, for a radial stick, of its
 *  partner too from the same shaping pass. Writes from input @p *first on.
 *  @return how many values are in @p out: 2 for a radial stick, else 1. */
uint8_t remappr_axes_values(uint8_t input, int16_t out[2], uint8_t *first);

/** Input @p input and its partner (input ^ 1) are one radial stick. */
bool remappr_axes_radial(uint8_t input);

/** Let a calibration capture see time pass (the ADC driver reports changes
 *  only, so a stick held still sends nothing). Call it every loop. */
void remappr_axes_tick(void);

/** A calibration capture runs on some input: the loop must keep ticking
 *  remappr_axes_tick() instead of sleeping until the next sample. */
bool remappr_axes_calibrating(void);

/** Changes whenever a setting or a calibration of any input does. */
uint32_t remappr_axes_generation(void);

/** What input @p input is read with: its calibration and its shaping. */
const struct remappr_joy_cal *remappr_axes_cal(uint8_t input);
const struct remappr_joy_axis_cfg *remappr_axes_shape(uint8_t input);

/** An UNDO would restore an earlier calibration of input @p input. */
bool remappr_axes_can_undo(uint8_t input);

/** Before the parts settle: input @p input starts with setting @p id at
 *  @p value, which so becomes its default (the board's own, a stick's
 *  inputs radial, say). @return 0, -EINVAL or -ENOENT. */
int remappr_axes_preset(uint8_t input, uint8_t id, int32_t value);

/** Take @p cal as input @p input's stored calibration (one an older store
 *  kept); the caller then stores it under the part. */
void remappr_axes_take_cal(uint8_t input, const struct remappr_joy_cal *cal);

/** Input @p input has a calibration of its own (not the board default). */
bool remappr_axes_calibrated(uint8_t input);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PART_AXES_H_ */
