/*
 * Remappr joystick — the gamepad / flight-stick report and what feeds it
 * (docs/input-layout-joystick-plan.md §4).
 *
 * One fixed 17-byte HID report, no report id:
 *
 *   u32 buttons (bit i = button i + 1) | u8 hat (low nibble; 8 = centred) |
 *   i16 X | i16 Y | i16 Z | i16 Rx | i16 Ry | i16 Rz        (little-endian)
 *
 * An analog input goes raw ADC count -> calibrated (min, centre, max) ->
 * -32767..32767 -> inner/outer deadzone -> response curve -> invert, and lands
 * on the report axis its config maps it to. Buttons, hat directions and axis
 * holds count their holders, so two inputs bound to the same button keep it
 * down until both let go. The d-pad's four directions combine into the hat
 * (opposite directions cancel); a 4-way hat reports a diagonal as its vertical
 * direction.
 *
 * Calibration belongs to the unit, not to a config: it is captured here
 * (remappr_joy_calib_*) and stored by the app in its own settings key.
 *
 * Pure C, no Zephyr, no allocation, integer math only, so it is unit-tested on
 * native_sim (tests/joystick).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_JOYSTICK_H_
#define REMAPPR_JOYSTICK_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/action.h> /* REMAPPR_GAMEPAD_*, struct remappr_action */

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes of the HID report. */
#define REMAPPR_JOY_REPORT_LEN 17U
/** Hat value when no direction is held (the HID null state). */
#define REMAPPR_JOY_HAT_CENTRED 8U
/** Most analog inputs a joystick may have (= report axes). */
#define REMAPPR_JOY_INPUTS_MAX REMAPPR_GAMEPAD_AXES
/** Full deflection on a report axis. */
#define REMAPPR_JOY_VALUE_MAX 32767

/** An analog input reports nowhere (TBL_JOYSTICK out_axis). */
#define REMAPPR_JOY_AXIS_OFF 0xFFU
/** Axis flags (TBL_JOYSTICK, SET_AXIS_MAP). */
#define REMAPPR_JOY_AXIS_FLAG_INVERT (1U << 0)
#define REMAPPR_JOY_AXIS_FLAGS_KNOWN 0x01U

/** Response curves (TBL_JOYSTICK curve). */
enum remappr_joy_curve {
	REMAPPR_JOY_CURVE_LINEAR     = 0, /* output = input                    */
	REMAPPR_JOY_CURVE_AGGRESSIVE = 1, /* quick off centre: 1 - (1 - t)^2   */
	REMAPPR_JOY_CURVE_RELAXED    = 2, /* gentle off centre: t^2            */
	REMAPPR_JOY_CURVE_PRECISE    = 3, /* finest near centre: t^3           */
};
#define REMAPPR_JOY_CURVE_LAST REMAPPR_JOY_CURVE_PRECISE

/** Hat ways (TBL_JOYSTICK hat_ways): every direction, or the four cardinals. */
#define REMAPPR_JOY_HAT_8WAY 8U
#define REMAPPR_JOY_HAT_4WAY 4U

/** Smallest raw span a calibration needs on each side of the centre. */
#define REMAPPR_JOY_CAL_MIN_SPAN 64

/** The report, before encoding. */
struct remappr_joy_report {
	uint32_t buttons;
	uint8_t  hat;
	int16_t  axis[REMAPPR_GAMEPAD_AXES];
};

/** Encode @p r into the 17-byte HID report @p out. */
void remappr_joy_report_encode(const struct remappr_joy_report *r,
			       uint8_t out[REMAPPR_JOY_REPORT_LEN]);

/* ---- one analog input ---------------------------------------------------- */

/** Where an input's raw counts sit: both ends and the rest position. */
struct remappr_joy_cal {
	int16_t min;
	int16_t centre;
	int16_t max;
};

/** What a config makes of an input (TBL_JOYSTICK entry, SET_AXIS_MAP,
 *  SET_DEADZONE). inner + outer < 100. */
struct remappr_joy_axis_cfg {
	uint8_t out_axis;  /* report axis 0..5, or REMAPPR_JOY_AXIS_OFF */
	uint8_t flags;     /* REMAPPR_JOY_AXIS_FLAG_*                   */
	uint8_t curve;     /* enum remappr_joy_curve                    */
	uint8_t inner_pct; /* centre deadzone, % of a half-range        */
	uint8_t outer_pct; /* edge band that reads as full, %           */
};

/** No config: input @p input reports on the same axis (off past the last),
 *  linear, no deadzone. */
void remappr_joy_axis_defaults(struct remappr_joy_axis_cfg *cfg, uint8_t input);

/** True when @p cfg is in range: a report axis or off, a known curve, and
 *  inner + outer below 100. Unknown flag bits are ignored, not refused. */
bool remappr_joy_axis_cfg_ok(const struct remappr_joy_axis_cfg *cfg);

/** True when @p cal has min < centre < max. */
bool remappr_joy_cal_ok(const struct remappr_joy_cal *cal);

/** @p raw against @p cal: -32767 at min, 0 at centre, 32767 at max (clamped). */
int16_t remappr_joy_normalize(int16_t raw, const struct remappr_joy_cal *cal);

/** A normalized value through @p cfg's deadzone, curve and invert. */
int16_t remappr_joy_shape(int16_t n, const struct remappr_joy_axis_cfg *cfg);

/** remappr_joy_shape(remappr_joy_normalize(raw, cal), cfg). */
int16_t remappr_joy_axis_value(int16_t raw, const struct remappr_joy_cal *cal,
			       const struct remappr_joy_axis_cfg *cfg);

/* ---- the report state ---------------------------------------------------- */

/** Hold counts and analog values the report is built from. */
struct remappr_joy_state {
	uint8_t button_held[REMAPPR_GAMEPAD_BUTTONS];
	uint8_t dir_held[4];                     /* up, right, down, left */
	uint8_t axis_held[REMAPPR_GAMEPAD_AXES];
	int16_t axis_hold[REMAPPR_GAMEPAD_AXES]; /* value while held      */
	int16_t axis[REMAPPR_GAMEPAD_AXES];      /* the analog value      */
	uint8_t hat_ways;
};

/** Nothing held, every axis centred. @p hat_ways 4 or 8 (anything else = 8). */
void remappr_joy_reset(struct remappr_joy_state *st, uint8_t hat_ways);

/** Let go of every button, direction and axis hold; analog values stay. */
void remappr_joy_release_all(struct remappr_joy_state *st);

/** One edge of button @p index (0..31). */
void remappr_joy_button(struct remappr_joy_state *st, uint8_t index, bool pressed);

/** One edge of hat direction @p dir (0 = up, clockwise; a diagonal holds both
 *  of its cardinals). */
void remappr_joy_hat_dir(struct remappr_joy_state *st, uint8_t dir, bool pressed);

/** One edge of a hold of report axis @p axis at @p value: while held, the axis
 *  reports @p value instead of its analog value. */
void remappr_joy_axis_hold(struct remappr_joy_state *st, uint8_t axis,
			   int16_t value, bool pressed);

/** The analog value of report axis @p axis. */
void remappr_joy_set_axis(struct remappr_joy_state *st, uint8_t axis, int16_t value);

/** The report @p st makes. */
void remappr_joy_snapshot(const struct remappr_joy_state *st,
			  struct remappr_joy_report *out);

/** The hat value of the held cardinals @p held (up, right, down, left). */
uint8_t remappr_joy_hat(const uint8_t held[4], uint8_t hat_ways);

/** What physical button @p position does with no binding: a d-pad direction
 *  (@p dpad_dir = hat direction 0..7) moves the hat, any other button reports
 *  button position + 1 (NONE past the 32nd). Pass @p dpad_dir < 0 for a plain
 *  button. */
struct remappr_action remappr_joy_default_action(uint16_t position, int dpad_dir);

/* ---- calibration capture ------------------------------------------------- */

/*
 * While it captures, a calibration also notes where the stick is held still:
 * a hold is a reading that stays within REMAPPR_JOY_SETTLE_DELTA counts for
 * REMAPPR_JOY_SETTLE_MS. It is timed, not counted: an ADC driver that reports
 * only changes sends a still stick no samples at all and a slow sweep many
 * small ones, so the caller passes the time with each sample and ticks the
 * capture between them (remappr_joy_calib_tick). Holds near the centre are
 * where the stick comes to rest, so the furthest one sizes the inner
 * deadzone; holds at an end are how far it is pushed, so the weakest sizes
 * the outer one (remappr_joy_calib_suggest). Anything between (a slow pass,
 * a diagonal) counts for neither.
 */
#define REMAPPR_JOY_SETTLE_DELTA   40
#define REMAPPR_JOY_SETTLE_MS      150U
/** Holds a capture keeps (the latest). */
#define REMAPPR_JOY_CALIB_HOLDS    16U
/** A hold within this % of a side from the centre is a rest. */
#define REMAPPR_JOY_REST_BAND_PCT  12U
/** A hold at least this % of a side from the centre is an end. */
#define REMAPPR_JOY_EDGE_BAND_PCT  90U
/** No suggestion: nothing was measured for it. */
#define REMAPPR_JOY_SUGGEST_NONE   0xFFU

/** One input's capture in progress (CALIBRATE: begin, centre, finish). */
struct remappr_joy_calib {
	bool    active;
	bool    centred;
	int16_t min;
	int16_t max;
	int16_t centre;
	/* The current still window: its band, when it opened (ms), whether it
	 * was taken as a hold. */
	int16_t  win_lo;
	int16_t  win_hi;
	uint32_t win_start;
	bool     held;
	/* The latest holds (midpoints of their windows), oldest overwritten. */
	uint8_t holds;
	uint8_t next_hold;
	int16_t hold[REMAPPR_JOY_CALIB_HOLDS];
};

/** Deadzones a finished capture suggests, % (REMAPPR_JOY_SUGGEST_NONE when it
 *  saw no hold for one). inner is the centre deadzone, outer the edge band
 *  that reads as full, as in struct remappr_joy_axis_cfg. */
struct remappr_joy_suggest {
	uint8_t inner_pct;
	uint8_t outer_pct;
};

/** remappr_joy_calib_finish() results. */
enum remappr_joy_calib_result {
	REMAPPR_JOY_CALIB_OK         = 0,
	REMAPPR_JOY_CALIB_NOT_READY  = -1, /* not begun, or no centre yet       */
	REMAPPR_JOY_CALIB_TOO_NARROW = -2, /* a side spans < CAL_MIN_SPAN counts */
};

/** Start a capture at @p raw (the current reading) at @p now_ms. */
void remappr_joy_calib_begin(struct remappr_joy_calib *c, int16_t raw,
			     uint32_t now_ms);

/** Widen the captured range by @p raw, read at @p now_ms, and follow the
 *  still window (no-op unless active). */
void remappr_joy_calib_sample(struct remappr_joy_calib *c, int16_t raw,
			      uint32_t now_ms);

/** Take the current still window as a hold once it has lasted
 *  REMAPPR_JOY_SETTLE_MS, with no new sample needed (no-op unless active).
 *  Call it between samples. */
void remappr_joy_calib_tick(struct remappr_joy_calib *c, uint32_t now_ms);

/** Take @p raw as the rest position. False unless active. */
bool remappr_joy_calib_centre(struct remappr_joy_calib *c, int16_t raw);

/** End the capture into @p out. Not ready or too narrow leaves it running. */
int remappr_joy_calib_finish(struct remappr_joy_calib *c, struct remappr_joy_cal *out);

/** Drop the capture. */
void remappr_joy_calib_cancel(struct remappr_joy_calib *c);

/** The deadzones @p c's holds suggest, against @p cal (the calibration it
 *  finished into): inner = the furthest rest + 1 %, outer = 100 - the weakest
 *  end + 1 %. The bands keep inner <= 13 % and outer <= 11 %. */
void remappr_joy_calib_suggest(const struct remappr_joy_calib *c,
			       const struct remappr_joy_cal *cal,
			       struct remappr_joy_suggest *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_JOYSTICK_H_ */
