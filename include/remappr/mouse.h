/*
 * Remappr pointer accumulator (architecture plan §15/§29, M9). A pointing
 * device (trackpad, trackball, optical sensor, mouse buttons) produces a stream
 * of relative motion and wheel deltas plus button make/break edges. HID and the
 * 2.4 GHz link both consume a coalesced snapshot — one report per output tick,
 * not one per raw event — so this module sums deltas (saturating) and latches
 * the button bitmap between snapshots.
 *
 * Pure C, no Zephyr dependency, no allocation, no floating point — deltas
 * accumulate in a wide intermediate and saturate to the §15 wire ranges only at
 * snapshot time, so it is native_sim-testable and shared by the mouse app's HID
 * sink and its radio sink. The snapshot fills a struct remappr_radio_mouse,
 * whose layout IS the 7-byte wire/HID report (lib/radio_proto), so the same
 * coalesced report fans to every transport with no re-encoding.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_MOUSE_H_
#define REMAPPR_MOUSE_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Highest mouse button index carried in the button bitmap (buttons 1..8). */
#define REMAPPR_MOUSE_BUTTON_MAX 7U

/**
 * Pointer accumulator. Deltas (dx/dy/wheel/hwheel) sum across raw events in a
 * wide intermediate and saturate to int16/int8 at snapshot; buttons latch as a
 * bitmap (bit N = button N+1). @ref dirty is set by any motion, wheel, or
 * button edge and cleared by a snapshot. Treat the fields as private — drive it
 * through the helpers below.
 */
struct remappr_mouse_acc {
	int32_t dx;       /**< pending X delta (wide; saturated at snapshot) */
	int32_t dy;       /**< pending Y delta */
	int32_t wheel;    /**< pending vertical wheel delta */
	int32_t hwheel;   /**< pending horizontal wheel (AC Pan) delta */
	uint8_t buttons;  /**< latched button bitmap (bit N = button N+1) */
	bool    dirty;    /**< something to report since the last snapshot */
};

/** Reset @p acc to its zero state (no pending deltas, no buttons, not dirty). */
void remappr_mouse_reset(struct remappr_mouse_acc *acc);

/** Accumulate a relative motion delta. Marks dirty when (@p dx | @p dy) != 0. */
void remappr_mouse_move(struct remappr_mouse_acc *acc, int32_t dx, int32_t dy);

/**
 * Accumulate a wheel delta: @p wheel vertical, @p hwheel horizontal (AC Pan).
 * Marks dirty when either is non-zero.
 */
void remappr_mouse_wheel(struct remappr_mouse_acc *acc, int32_t wheel,
			 int32_t hwheel);

/**
 * Latch a button edge. @p button is 0-based (0 = button 1) and ignored when
 * past REMAPPR_MOUSE_BUTTON_MAX. Marks dirty only when the bit actually changes.
 */
void remappr_mouse_button(struct remappr_mouse_acc *acc, uint8_t button,
			  bool pressed);

/** Replace the whole button bitmap. Marks dirty when it differs from current. */
void remappr_mouse_set_buttons(struct remappr_mouse_acc *acc, uint8_t buttons);

/** @return true when @p acc has motion, a wheel delta, or a button change to send. */
bool remappr_mouse_pending(const struct remappr_mouse_acc *acc);

/**
 * Coalesce the pending state into @p out (a struct remappr_radio_mouse, whose
 * layout is the wire/HID report): saturated deltas + the current button bitmap.
 * Clears the pending deltas and the dirty flag; the button bitmap is retained
 * (a held button keeps reporting down until released). @return true if a report
 * was produced (was dirty), false if nothing changed and @p out is untouched.
 */
bool remappr_mouse_snapshot(struct remappr_mouse_acc *acc,
			    struct remappr_radio_mouse *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_MOUSE_H_ */
