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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
/** Buttons a button map covers (indices 0..REMAPPR_MOUSE_BUTTON_MAX). */
#define REMAPPR_MOUSE_BUTTONS 8U
/** Button-map entry: this physical button reports nothing. */
#define REMAPPR_MOUSE_BUTTON_OFF 0xFFU

/* Motion flags (TBL_MOUSE byte 5 from table version 2; struct
 * remappr_mouse_motion). Swap happens before the inverts, so INVERT_X always
 * flips the reported X. */
#define REMAPPR_MOUSE_FLAG_INVERT_X      (1U << 0)
#define REMAPPR_MOUSE_FLAG_INVERT_Y      (1U << 1)
#define REMAPPR_MOUSE_FLAG_INVERT_WHEEL  (1U << 2)
#define REMAPPR_MOUSE_FLAG_INVERT_HWHEEL (1U << 3)
#define REMAPPR_MOUSE_FLAG_SWAP_XY       (1U << 4)
#define REMAPPR_MOUSE_FLAGS_KNOWN        0x1FU

/** Largest scroll divisor (wheel counts per reported step). */
#define REMAPPR_MOUSE_SCROLL_DIV_MAX 16U

/** Most DPI stages a config may list (TBL_MOUSE v3; input-layout plan §3). */
#define REMAPPR_MOUSE_DPI_STAGES_MAX 5U

/** One point on the pointer acceleration curve (input speed -> output gain). */
struct remappr_mouse_accel_point {
	uint16_t speed_in;   /* input speed threshold (counts per sample)   */
	uint16_t mult_x100;  /* output multiplier x100 (100 = 1.0x)         */
};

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

/* ---- motion transform (device-config plan, step 3) ---------------------------
 *
 * What a mouse's config does to its raw sensor samples before they reach the
 * accumulator: swap and invert the axes, scale the counts from the sensor's
 * resolution to the configured one, apply the acceleration curve, divide the
 * wheel, and remap the buttons. Integer math with per-axis remainders, so slow
 * motion below one output count is carried, not lost. Pure; the image owns the
 * settings and one transform state.
 */

/** Motion settings. remappr_mouse_motion_defaults() gives the identity. */
struct remappr_mouse_motion {
	uint16_t native_cpi;     /**< sensor counts per inch; 0 = no scaling     */
	uint16_t cpi;            /**< reported counts per inch; 0 = native_cpi   */
	uint8_t  flags;          /**< REMAPPR_MOUSE_FLAG_*                       */
	uint8_t  scroll_divisor; /**< wheel counts per reported step; 0/1 = 1:1  */
	uint8_t  accel_point_count;
	/** Curve, ascending by speed_in; NULL / 0 points = flat (1.0x). */
	const struct remappr_mouse_accel_point *accel;
	/** Physical button i reports as button_map[i]; REMAPPR_MOUSE_BUTTON_OFF
	 *  drops it. */
	uint8_t  button_map[REMAPPR_MOUSE_BUTTONS];
};

/** Remainders carried between samples (sub-count motion, partial wheel steps). */
struct remappr_mouse_xform {
	int64_t rem_x;
	int64_t rem_y;
	int32_t rem_wheel;
	int32_t rem_hwheel;
};

/** Identity settings: no scaling, no curve, 1:1 wheel, buttons unchanged. */
void remappr_mouse_motion_defaults(struct remappr_mouse_motion *m);

/** Drop the carried remainders (after the settings change). */
void remappr_mouse_xform_reset(struct remappr_mouse_xform *x);

/**
 * Multiplier x100 the curve gives at @p speed: the last point whose speed_in is
 * at or below it, or 100 (1.0x) when none is. Shared with keyboard_node's key-
 * driven pointer, which feeds its held time as the speed.
 */
uint16_t remappr_mouse_accel_mult(const struct remappr_mouse_accel_point *pts,
				  uint8_t count, uint32_t speed);

/**
 * Transform one raw motion sample (@p dx, @p dy in sensor counts) into the
 * deltas to accumulate (*@p out_x, *@p out_y): swap, invert, scale by
 * cpi / native_cpi and by the curve at this sample's speed (max |d|).
 */
void remappr_mouse_xform_move(struct remappr_mouse_xform *x,
			      const struct remappr_mouse_motion *m,
			      int32_t dx, int32_t dy, int32_t out[2]);

/** Transform one raw wheel sample: invert, then divide by scroll_divisor. */
void remappr_mouse_xform_wheel(struct remappr_mouse_xform *x,
			       const struct remappr_mouse_motion *m,
			       int32_t wheel, int32_t hwheel, int32_t out[2]);

/** The button index physical @p button reports as, or -1 when it is dropped
 *  or out of range. */
int remappr_mouse_map_button(const struct remappr_mouse_motion *m,
			     uint8_t button);

/* ---- DPI stages and sniper (input-layout plan §3) ---------------------------
 *
 * What the DEVICE actions on a mouse button do to the DPI: step through the
 * config's stages, set a DPI, or hold a sniper DPI. A button's choice stands
 * over the base DPI (the config's, or the app's live SET_DPI) until the base
 * changes; a held sniper stands over both. Pure; the image owns one state.
 */

/** DPI-button state. Drive it through the helpers below. */
struct remappr_mouse_dpi {
	uint16_t stages[REMAPPR_MOUSE_DPI_STAGES_MAX];
	uint8_t  count;  /**< stages listed; 0 = the stage steps do nothing */
	uint8_t  stage;  /**< the stage last stepped to                     */
	uint16_t chosen; /**< DPI a button chose; 0 = none, the base applies */
	uint16_t sniper; /**< DPI while a sniper button is held; 0 = none    */
};

/** Start on @p stage of @p count @p stages (count clamped to the maximum, stage
 *  to the list), with no button choice and no sniper held. */
void remappr_mouse_dpi_init(struct remappr_mouse_dpi *d, const uint16_t *stages,
			    uint8_t count, uint8_t stage);

/** The DPI in force: a held sniper, else a button's choice, else @p base. */
uint16_t remappr_mouse_dpi_in_force(const struct remappr_mouse_dpi *d,
				    uint16_t base);

/**
 * Apply one edge of a DEVICE action (enum remappr_device_action, <remappr/
 * action.h>) with its DPI @p value. The stage steps and DPI_SET act on the
 * press; SNIPER holds its DPI from press to release. Unknown actions do nothing.
 * @return true when the DPI in force may have changed.
 */
bool remappr_mouse_dpi_action(struct remappr_mouse_dpi *d, uint8_t action,
			      uint16_t value, bool pressed);

/** Drop a button's choice, so the base applies again (the app set the DPI). */
void remappr_mouse_dpi_forget(struct remappr_mouse_dpi *d);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_MOUSE_H_ */
