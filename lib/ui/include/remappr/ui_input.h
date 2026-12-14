/*
 * Remappr shared UI/sensor input normalization (Phase E, §12/§29). PURE C.
 *
 * A composable toolbox of single-responsibility helpers that lift the
 * input-normalizing behaviors today open-coded in app/keyboard_node and
 * app/mouse, so every personality shares ONE tested implementation:
 *
 *   1. ENCODER  relative axis  -> detents (N-counts-per-detent accumulation)
 *   2. SLIDER   ADC abs sample -> 0..255 brightness, deadband-gated
 *   3. POINTER  mouse REL/BTN  -> axis class + 0-based button index
 *   4. KEY      input code     -> physical position (caller-supplied table)
 *
 * There is deliberately NO central event type and NO dispatcher: the glue
 * composes these primitives in whatever order each personality needs, exactly
 * as lib/mouse (struct remappr_mouse_acc + free functions) and lib/role_mgr
 * (pure resolve(in, out)) are composed. State that must persist between calls
 * lives in two tiny PODs passed by pointer; the rest is stateless. No malloc,
 * no globals, no kernel/device API, no floating point -> native_sim ztest-able.
 *
 * --- HOST REPRESENTATION ONLY (frozen-wire contract) ----------------------
 * The on-wire INPUT_EVENT (node_proto.h) is a FROZEN 6-byte record with NO
 * field for encoder delta / pointer dx,dy / slider value, and enum
 * remappr_input_kind only defines KEY=0x0/ENCODER=0x1/POINTER=0x2. So this lib
 * is a HOST view: motion is NEVER serialized through here. enum remappr_ui_kind
 * MIRRORS those three frozen values BY VALUE (so a host kind narrows to a wire
 * nibble without translation) and adds HOST-ONLY SLIDER/TOUCH/JOYSTICK that
 * MUST NOT be serialized. This header keeps ZERO node_proto dependency (mirror
 * idiom, cf. role.h); the byte-equality is _Static_assert'd in ui_input.c, and
 * remappr_ui_kind_is_wire() makes the host-only boundary a callable check
 * rather than a prose-only rule.
 *
 * --- OPTIONAL ZEPHYR INCLUDE (flagged) ------------------------------------
 * By default this pulls <zephyr/dt-bindings/input/input-event-codes.h> for the
 * INPUT_EV_x / INPUT_REL_x / INPUT_BTN_x CONSTANTS only (that header is pure
 * #defines: no kernel, no devices, and it is exactly what app/mouse already
 * includes, so purity and native_sim-testability hold). The values are
 * ABI-stable Linux input codes; a strict non-Zephyr host harness may define
 * REMAPPR_UI_INPUT_NO_INPUT_CODES before including this header and supply its
 * own code macros, dropping the include entirely.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#ifndef REMAPPR_UI_INPUT_H_
#define REMAPPR_UI_INPUT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef REMAPPR_UI_INPUT_NO_INPUT_CODES
/* Constants only (INPUT_EV_x / INPUT_REL_x / INPUT_BTN_x); no kernel or device
 * API is referenced. */
#include <zephyr/dt-bindings/input/input-event-codes.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * Kinds — host vocabulary; low 3 values pinned to the FROZEN wire nibble
 * ========================================================================== */

/**
 * Host-side input source / event class. The low three values are byte-equal to
 * the FROZEN on-wire nibble enum remappr_input_kind (node_proto.h):
 *
 *     REMAPPR_UI_KIND_KEY     == REMAPPR_INPUT_KEY     (0x0)
 *     REMAPPR_UI_KIND_ENCODER == REMAPPR_INPUT_ENCODER (0x1)
 *     REMAPPR_UI_KIND_POINTER == REMAPPR_INPUT_POINTER (0x2)
 *
 * so a host kind forwards to the wire path without translation. This header
 * keeps NO node_proto dependency (mirror idiom, cf. role.h); the equality is
 * _Static_assert'd in ui_input.c. The higher values are HOST-ONLY: SLIDER/
 * TOUCH/JOYSTICK have no wire nibble and MUST NOT be serialized to an
 * INPUT_EVENT record. 0x6..0xF stay reserved so a future input class is added
 * without renumbering or wire churn.
 */
enum remappr_ui_kind {
	REMAPPR_UI_KIND_KEY      = 0x0, /**< wire-aligned: a key/button position  */
	REMAPPR_UI_KIND_ENCODER  = 0x1, /**< wire-aligned: a rotary detent        */
	REMAPPR_UI_KIND_POINTER  = 0x2, /**< wire-aligned: relative pointer/wheel */
	REMAPPR_UI_KIND_SLIDER   = 0x3, /**< host-only: absolute axis (no wire)   */
	REMAPPR_UI_KIND_TOUCH    = 0x4, /**< host-only, reserved (no logic yet)   */
	REMAPPR_UI_KIND_JOYSTICK = 0x5, /**< host-only, reserved (no logic yet)   */
	/* 0x6..0xF reserved for future host-only input classes. */
};

/** Highest kind value that has a wire-nibble counterpart (POINTER). Kinds
 *  above this are host-only and must never be serialized to an INPUT_EVENT. */
#define REMAPPR_UI_KIND_WIRE_MAX REMAPPR_UI_KIND_POINTER

/** Highest kind value with normalization logic implemented (for diagnostics). */
#define REMAPPR_UI_KIND_MAX_KNOWN REMAPPR_UI_KIND_SLIDER

/**
 * @return true iff @p kind has an on-wire INPUT_EVENT nibble (KEY/ENCODER/
 * POINTER). The glue MUST NOT serialize a kind for which this is false; the
 * host-only contract is thus callable, not merely documented.
 */
static inline bool remappr_ui_kind_is_wire(enum remappr_ui_kind kind)
{
	return (int)kind <= (int)REMAPPR_UI_KIND_WIRE_MAX;
}

/** Rotation sense of an accumulated encoder detent (V>=0 is CW, as today). */
enum remappr_ui_rotation {
	REMAPPR_UI_CW  = 0, /**< clockwise / positive relative axis (V>=0)  */
	REMAPPR_UI_CCW = 1, /**< counter-clockwise / negative relative axis */
};

/* ==========================================================================
 * Neutral raw sample (optional convenience seam — keeps Zephyr out of the lib)
 * ========================================================================== */

/** Raw class tags, mirroring Zephyr's INPUT_EV_KEY/REL/ABS so the glue may
 *  assign raw.type straight across without including input.h for them. */
enum remappr_ui_ev_type {
	REMAPPR_UI_EV_KEY = 0x01, /**< INPUT_EV_KEY: key/button make-break     */
	REMAPPR_UI_EV_REL = 0x02, /**< INPUT_EV_REL: relative axis (enc/ptr)   */
	REMAPPR_UI_EV_ABS = 0x03, /**< INPUT_EV_ABS: absolute axis (slider)    */
};

/**
 * Neutral mirror of a Zephyr input_event's four load-bearing scalars. The glue
 * copies these off struct input_event FIELD BY FIELD (never casts the struct),
 * so this lib never sees a Zephyr type. This struct is an OPTIONAL convenience:
 * the per-source primitives below take plain scalars and can be called without
 * it; remappr_ui_raw exists only to make the glue's one call site memcpy-able
 * into a msgq slot and to carry @ref sync for the pointer path. It is also the
 * output element type of remappr_ui_encoder_expand().
 */
struct remappr_ui_raw {
	/* Widest first (host-only struct, never serialized, initialized by field
	 * name everywhere). */
	/** The device that reported it, opaque here (a Zephyr struct device * in
	 *  the glue), so a personality can name its source (which encoder, which
	 *  part) without decoding the event code. NULL when not known. */
	const void *src;
	int32_t  value; /**< rel delta, abs raw sample, or key value (0/1)        */
	uint16_t code;  /**< INPUT_REL_x / INPUT_BTN_x / INPUT_KEY_x / INPUT_ABS_x */
	uint8_t  type;  /**< enum remappr_ui_ev_type */
	bool     sync;  /**< raw report-boundary flag (coalesce cue), preserved   */
};

/* ==========================================================================
 * 1. ENCODER — relative axis -> detents, with N-counts-per-detent accumulation
 * ========================================================================== */

/**
 * Encoder detent accumulator (POD; treat fields as private). @ref residual
 * carries leftover counts that did not complete a detent, so an encoder that
 * emits multiple raw counts per physical detent (counts_per_detent > 1) only
 * fires once a whole detent is crossed. Zero-initialize or call
 * remappr_ui_encoder_reset() before first use. One instance per physical knob.
 */
struct remappr_ui_encoder {
	int32_t residual; /**< signed counts accumulated toward the next detent */
};

/** Result of feeding one relative sample into an encoder accumulator. */
struct remappr_ui_detents {
	enum remappr_ui_rotation dir;   /**< sense of @ref steps (CW iff V>=0) */
	uint32_t                 steps; /**< whole detents completed this feed  */
};

/** Reset @p enc to its zero state (no residual). No-op when @p enc is NULL. */
void remappr_ui_encoder_reset(struct remappr_ui_encoder *enc);

/**
 * Feed one INPUT_EV_REL value into the detent accumulator.
 *
 * Byte-faithful lift of app/keyboard_node input_cb (main.c:169-184):
 *   dir = (rel >= 0) ? CW : CCW;   magnitude = |rel| counts.
 *
 * With @p counts_per_detent <= 1 (the default that reproduces today EXACTLY,
 * one detent per count) every count is one detent and @ref residual stays 0.
 * With a larger divisor, the SIGNED @p rel is added to a residual and the
 * number of WHOLE detents crossed is emitted, the remainder retained in @p enc;
 * a direction reversal (opposite-sign rel vs a non-zero residual) DISCARDS the
 * opposite-sign residual before accumulating, so a back-and-forth wiggle does
 * not bank phantom detents.
 *
 * EDGE CASES (all faithful / required):
 *   - rel == 0 yields {dir = CW, steps = 0} (today's "V==0 counts as CW/0").
 *   - INT32_MIN magnitude is computed as (uint32_t)INT32_MAX + 1 directly, so
 *     the UB of abs(INT32_MIN) / -INT32_MIN never occurs.
 *   - @p counts_per_detent <= 0 is treated as 1.
 *
 * @param enc               accumulator state (NULL -> stateless, acts as d==1)
 * @param rel               raw INPUT_EV_REL value (signed counts)
 * @param counts_per_detent raw counts per physical detent (<=0 means 1)
 * @param out               decoded {dir, steps}; ALWAYS written when non-NULL
 * @return steps (convenience for the glue's `for (i < steps)` tap loop)
 */
uint32_t remappr_ui_encoder_feed(struct remappr_ui_encoder *enc, int32_t rel,
				 int32_t counts_per_detent,
				 struct remappr_ui_detents *out);

/**
 * Expand a decoded turn into raw {code, value} press+release pairs, written
 * into a caller buffer. This is the testable, code-AGNOSTIC form of the loop
 * today open-coded in input_cb (main.c:174-182): for each of @p steps detents
 * it writes a press (value=1) then a release (value=0) of @p cw_code (when
 * @p dir == CW) or @p ccw_code (when @p dir == CCW). The synthetic CODE and the
 * press-then-release ORDER are passed in, so no key-emission policy lives in
 * the lib.
 *
 * NO cap-drop divergence: it writes at most @p cap pairs (2*@p cap events) but
 * the RETURN value is the total number of pairs the turn REQUIRED (== steps).
 * When the return exceeds @p cap the caller knows it under-wrote and drops the
 * remainder at its queue, exactly as today's loop drops at the msgq — the lib
 * never silently swallows detents.
 *
 * @param dir       rotation sense from remappr_ui_encoder_feed
 * @param steps     detent count from remappr_ui_encoder_feed
 * @param cw_code   synthetic input code for a CW detent (e.g. 0x0F00)
 * @param ccw_code  synthetic input code for a CCW detent (e.g. 0x0F01)
 * @param out_pairs caller buffer for the events (may be NULL iff @p cap == 0);
 *                  holds 2 events per pair, so it must fit 2*@p cap events
 * @param cap       capacity of @p out_pairs in PAIRS (each pair = 2 events)
 * @return total pairs the turn required (== @p steps); writes min(steps, cap)
 */
uint32_t remappr_ui_encoder_expand(enum remappr_ui_rotation dir, uint32_t steps,
				   uint16_t cw_code, uint16_t ccw_code,
				   struct remappr_ui_raw *out_pairs, size_t cap);

/* ==========================================================================
 * 2. SLIDER — absolute ADC sample -> 0..255 brightness, deadband-gated
 * ========================================================================== */

/** Default jitter deadband (0..255 units), lifted verbatim from FADER_DEADBAND. */
#define REMAPPR_UI_SLIDER_DEADBAND_DEFAULT 4

/** Fallback full-scale denominator when resolution is unusable, lifted verbatim
 *  from fader_poll's `(max > 0 ? max : 4095)` guard. */
#define REMAPPR_UI_SLIDER_FALLBACK_MAX 4095

/**
 * Slider state (POD; private). @ref last_val is the last PUBLISHED 0..255 value;
 * the -1 sentinel (set by reset) forces the FIRST sample to publish.
 * Deadband-suppressed samples do NOT update @ref last_val, so drift is measured
 * against the last PUBLISHED value — byte-faithful to fader_poll. One instance
 * per physical slider.
 */
struct remappr_ui_slider {
	int16_t last_val; /**< last published 0..255, or -1 before first publish */
};

/** Reset @p sl to the pre-first-sample sentinel state (forces next publish).
 *  No-op when @p sl is NULL. */
void remappr_ui_slider_reset(struct remappr_ui_slider *sl);

/**
 * Map one raw ADC sample to 0..255 brightness and decide whether to publish.
 *
 * Byte-faithful lift of fader_poll (main.c:850-857):
 *   max   = (1 << resolution_bits) - 1;
 *   val   = raw * 255 / (max > 0 ? max : 4095);   [integer, MULTIPLY FIRST]
 *   delta = |val - last_val|;
 *   publish IFF (last_val < 0) OR delta >= deadband;
 *   on publish: last_val = val and *out_val = val.
 *
 * The FIRST sample always publishes (the -1 sentinel short-circuits the
 * deadband). Suppressed samples leave @p sl AND @p out_val untouched and return
 * false. Multiply-first ordering is mandatory: it preserves the exact integer
 * truncation of the original. Oversampling/calibration/the hardware read are
 * ADC-hardware concerns owned by the glue poll loop; this takes the raw count.
 *
 * @param sl              slider state (required; NULL -> returns false)
 * @param raw             raw ADC count
 * @param resolution_bits ADC resolution; the (1<<bits)-1 max; <=0 (or a max of
 *                        0) uses the 4095 fallback denominator
 * @param deadband        min |delta| to publish after the first sample (e.g. 4);
 *                        <=0 publishes every sample after the first
 * @param out_val         receives the 0..255 brightness ONLY when publishing
 * @return true iff a new brightness was published (and *out_val written)
 */
bool remappr_ui_slider_update(struct remappr_ui_slider *sl, uint16_t raw,
			      int resolution_bits, int deadband,
			      uint8_t *out_val);

/**
 * Publish @p val (0..255) through the deadband: the first value after a reset
 * always goes out, later ones only once they move @p deadband or more from
 * the last one published, or reach an end (0 / 255) not yet published. The
 * deadband half of remappr_ui_slider_update.
 * @return true iff *@p out_val was written.
 */
bool remappr_ui_slider_gate(struct remappr_ui_slider *sl, uint8_t val, int deadband,
			    uint8_t *out_val);

/** The last three raw reads of a slider, for remappr_ui_slider_median3(). */
struct remappr_ui_slider_median {
	uint16_t s[3];
	uint8_t next; /**< slot the next read goes in */
	bool primed;  /**< false until the first read, which fills every slot */
};

/**
 * Feed one raw read and return the median of the last three. One outlying
 * read (a wiper bounce, a disturbed or calibrating conversion) never reaches
 * the output; a real move does, one read later. The first read fills all
 * three slots, so it comes straight out.
 */
uint16_t remappr_ui_slider_median3(struct remappr_ui_slider_median *m, uint16_t raw);

/** A slider's travel: raw counts @ref lo .. @ref hi read as 0..255 (past
 *  either end clamps), turned around when @ref invert is set. */
struct remappr_ui_slider_map {
	uint16_t lo;
	uint16_t hi;
	bool invert;
};

/** Raw count @p raw on travel @p m, as 0..255 (0 when @p m is NULL or its
 *  ends are not lo < hi). Multiply first, as remappr_ui_slider_update. */
uint8_t remappr_ui_slider_scale(uint16_t raw, const struct remappr_ui_slider_map *m);

/** The ends a calibration sweep has seen. */
struct remappr_ui_slider_capture {
	uint16_t lo;
	uint16_t hi;
	bool active;
	bool seen;    /* at least one sample since begin */
	uint8_t skip; /* reads to drop before the first one is kept (begin sets 0) */
};

/** Start a sweep (forgets what an earlier one saw). */
void remappr_ui_slider_capture_begin(struct remappr_ui_slider_capture *c);

/** One raw sample while the sweep runs (ignored when it does not). */
void remappr_ui_slider_capture_feed(struct remappr_ui_slider_capture *c, uint16_t raw);

/** Stop the sweep without a result. */
void remappr_ui_slider_capture_cancel(struct remappr_ui_slider_capture *c);

/**
 * End the sweep: its ends become *@p lo / *@p hi when they lie at least
 * @p min_span counts apart (a sweep that did not travel is refused and keeps
 * running). @return true when taken.
 */
bool remappr_ui_slider_capture_finish(struct remappr_ui_slider_capture *c, uint16_t min_span,
				      uint16_t *lo, uint16_t *hi);

/** How far the readings a running capture has seen lie apart (raw counts),
 *  without ending it: a rest's jitter. @return false before its first sample
 *  or when it is not running. */
bool remappr_ui_slider_capture_spread(const struct remappr_ui_slider_capture *c,
				      uint16_t *spread);

/** A raw-count @p spread on travel @p lo .. @p hi in 0..255 steps, rounded up
 *  (255 when the travel is empty). */
uint8_t remappr_ui_slider_noise(uint16_t spread, uint16_t lo, uint16_t hi);

/* ==========================================================================
 * 3. POINTER — REL/BTN decode helpers (stateless; feed lib/mouse accumulator)
 * ========================================================================== */

/**
 * Pointer relative axis after REL_* normalization. The glue routes the returned
 * axis + the event's signed value into the SHIPPED lib/mouse accumulator
 * (struct remappr_mouse_acc via remappr_mouse_move/remappr_mouse_wheel), then
 * snapshots at the sync boundary — the proven coalesce/saturate path is reused,
 * not re-implemented here.
 */
enum remappr_ui_pointer_axis {
	REMAPPR_UI_AXIS_NONE   = 0, /**< code is not a recognized REL_* axis        */
	REMAPPR_UI_AXIS_DX     = 1, /**< REL_X  -> horizontal motion -> move(v, 0)  */
	REMAPPR_UI_AXIS_DY     = 2, /**< REL_Y  -> vertical motion   -> move(0, v)  */
	REMAPPR_UI_AXIS_WHEEL  = 3, /**< REL_WHEEL -> vertical wheel  -> wheel(v, 0) */
	REMAPPR_UI_AXIS_HWHEEL = 4, /**< REL_HWHEEL/REL_MISC -> horiz -> wheel(0, v) */
};

/**
 * Classify an INPUT_EV_REL code into a pointer axis (stateless). Byte-faithful
 * lift of app/mouse apply_event's REL switch (mouse/main.c:90-98):
 * REL_X->DX, REL_Y->DY, REL_WHEEL->WHEEL, REL_HWHEEL|REL_MISC->HWHEEL, else
 * NONE. The caller pairs the returned axis with the event value when feeding
 * lib/mouse (see the enum doc for the exact move/wheel call per axis).
 *
 * @param rel_code an INPUT_REL_* code
 * @return the axis, or REMAPPR_UI_AXIS_NONE if unrecognized
 */
enum remappr_ui_pointer_axis remappr_ui_pointer_axis(uint16_t rel_code);

/** Highest pointer button index this lib maps (TASK = 7), 0-based. Matches
 *  REMAPPR_MOUSE_BUTTON_MAX in lib/mouse. */
#define REMAPPR_UI_POINTER_BUTTON_MAX 7

/**
 * Map a BTN_* code to its 0-based HID mouse button index (stateless).
 * Byte-faithful lift of app/mouse button_index (mouse/main.c:73-86):
 * LEFT=0, RIGHT=1, MIDDLE=2, BACK=3, FORWARD=4, SIDE=5, EXTRA=6, TASK=7;
 * any other code returns -1.
 *
 * @param btn_code an INPUT_BTN_* code
 * @return 0..7, or -1 if @p btn_code is not a handled mouse button
 */
int remappr_ui_pointer_button_index(uint16_t btn_code);

/**
 * Pressed-ness of an INPUT_EV_KEY value (pressed == value != 0), lifted from
 * app/mouse (`me->value != 0`) and keyboard_node. Trivial but named so the
 * press/release convention is documented in ONE place and shared by pointer
 * buttons, key forwarding, and the encoder tap expander.
 */
static inline bool remappr_ui_value_pressed(int32_t value)
{
	return value != 0;
}

/* ==========================================================================
 * 4. KEY — input code -> position via caller-supplied table (first-match)
 * ========================================================================== */

/**
 * One row of a key code->position table. Byte-faithful to keyboard_node's
 * code_to_position (main.c:144-152), which returns the array INDEX of the first
 * matching row: the table carries only the match key (the input code), and the
 * position IS the row index. Callers that need a sparse/non-contiguous layout
 * express it by ordering rows; the position handed to the engine is the index.
 */
struct remappr_ui_keymap_entry {
	uint16_t input_code; /**< the INPUT_KEY_x or synthetic code to match */
};

/**
 * Resolve a key code to a 0-based position by linear FIRST-match over @p table
 * (@p n entries). Byte-faithful lift of code_to_position: returns the index of
 * the first row whose input_code == @p code, or -1 if none / @p table NULL /
 * @p n == 0.
 *
 * Position-only: the caller forwards the key VALUE (press/release) verbatim
 * alongside the position; this function never swallows or transforms the value.
 *
 * @param table caller-owned array of entries (may be NULL)
 * @param n     number of entries
 * @param code  input code to look up
 * @return position index (>= 0), or -1 if unmapped
 */
int remappr_ui_code_lookup(const struct remappr_ui_keymap_entry *table,
			   size_t n, uint16_t code);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_UI_INPUT_H_ */
