/*
 * Remappr part registry (docs/plans/sensor-settings-plan.md §5): the well-known ids a
 * part adapter uses for its class, its settings, their option codes,
 * procedures and metrics. Shared by devicetree (`remappr,setting-defaults =
 * <ID VALUE ...>`), the firmware, the wire and the app, so a value means the
 * same everywhere. (Named after sensors, the first parts; the ids are every
 * part's.)
 *
 * Append-only and wire-frozen once shipped, like the namespace registry. A
 * part lists the ids it supports in its adapter, and its adapter says which
 * of them the personality drives (flag PERSONALITY); nothing here says which
 * part supports what.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
/* pattern-check: skip registry constants shared with devicetree, no logic */

#ifndef DT_BINDINGS_REMAPPR_SENSOR_H_
#define DT_BINDINGS_REMAPPR_SENSOR_H_

/* ---- sensor classes (GET_SENSORS) ----------------------------------------- */
#define REMAPPR_SENSOR_CLASS_POINTER 1 /* optical / trackball motion */
#define REMAPPR_SENSOR_CLASS_TOUCH   2 /* touch surface              */
#define REMAPPR_SENSOR_CLASS_IMU     3 /* inertial measurement unit  */
#define REMAPPR_SENSOR_CLASS_ANALOG  4 /* analog axes                */
#define REMAPPR_SENSOR_CLASS_MATRIX  5 /* scanned key matrix         */
#define REMAPPR_SENSOR_CLASS_ENCODER 6 /* rotary encoder (detents)   */
#define REMAPPR_SENSOR_CLASS_BUTTONS   7  /* discrete buttons           */
#define REMAPPR_SENSOR_CLASS_LED_STRIP 8  /* addressable LEDs           */
#define REMAPPR_SENSOR_CLASS_LED       9  /* simple status LED          */
#define REMAPPR_SENSOR_CLASS_HAPTIC    10 /* haptic actuator            */
#define REMAPPR_SENSOR_CLASS_DISPLAY   11 /* OLED / display             */
#define REMAPPR_SENSOR_CLASS_SLIDER    12 /* analog slider / fader      */
#define REMAPPR_SENSOR_CLASS_BATTERY   13 /* battery / fuel gauge       */

/* ---- settings ----------------------------------------------------------------
 * 0x01-0x0F: driven by the personality (flag PERSONALITY), not set directly.
 */
#define REMAPPR_SENSOR_RESOLUTION  0x01 /* INT, cpi              */
#define REMAPPR_SENSOR_READ_PERIOD 0x02 /* INT, us between reads */

/* 0x10-0x1F: tracking. */
#define REMAPPR_SENSOR_LIFT_CUTOFF      0x10 /* ENUM, REMAPPR_SENSOR_LIFT_*      */
#define REMAPPR_SENSOR_ANGLE_SNAP       0x11 /* BOOL                             */
#define REMAPPR_SENSOR_ANGLE_TUNE       0x12 /* INT, degrees                     */
#define REMAPPR_SENSOR_PERFORMANCE_MODE 0x13 /* ENUM, REMAPPR_SENSOR_PERF_*      */
#define REMAPPR_SENSOR_STAY_AWAKE       0x14 /* BOOL, rest modes off             */
#define REMAPPR_SENSOR_MOTION_SYNC      0x15 /* BOOL, reads synced to the host   */

/* 0x20-0x2F: power (rest modes). */
#define REMAPPR_SENSOR_RUN_DOWNSHIFT_MS   0x20 /* INT, ms */
#define REMAPPR_SENSOR_REST1_PERIOD_MS    0x21 /* INT, ms */
#define REMAPPR_SENSOR_REST1_DOWNSHIFT_MS 0x22 /* INT, ms */
#define REMAPPR_SENSOR_REST2_PERIOD_MS    0x23 /* INT, ms */
#define REMAPPR_SENSOR_REST2_DOWNSHIFT_MS 0x24 /* INT, ms */
#define REMAPPR_SENSOR_REST3_PERIOD_MS    0x25 /* INT, ms */

/* 0x30-0x3F: scanning (a key matrix). */
#define REMAPPR_SENSOR_SCAN_PERIOD_MS      0x30 /* INT, ms between full scans    */
#define REMAPPR_SENSOR_DEBOUNCE_PRESS_MS   0x31 /* INT, ms a press must hold     */
#define REMAPPR_SENSOR_DEBOUNCE_RELEASE_MS 0x32 /* INT, ms a release must hold   */
#define REMAPPR_SENSOR_SLEEP_SCAN_MS       0x33 /* INT, ms between scans asleep  */
#define REMAPPR_SENSOR_EAGER_PRESS         0x34 /* BOOL, press on the first read */

/* 0x40-0x4F: analog axes (each per channel). */
#define REMAPPR_SENSOR_AXIS_INVERT     0x40 /* BOOL                                  */
#define REMAPPR_SENSOR_AXIS_RADIAL     0x41 /* BOOL, pairs with the next channel     */
#define REMAPPR_SENSOR_AXIS_CURVE      0x42 /* ENUM, REMAPPR_SENSOR_CURVE_*          */
#define REMAPPR_SENSOR_DEADZONE_INNER  0x43 /* INT, % of a half-range at the centre */
#define REMAPPR_SENSOR_DEADZONE_OUTER  0x44 /* INT, % at the edge read as full       */
#define REMAPPR_SENSOR_DEADBAND        0x45 /* INT, smallest change reported (0..255) */

/* 0x50-0x5F: an output (LEDs, a display) while the device sleeps. */
#define REMAPPR_SENSOR_SLEEP_MODE    0x50 /* ENUM, REMAPPR_SENSOR_SLEEP_*        */
#define REMAPPR_SENSOR_SLEEP_DIM_PCT 0x51 /* INT, % of full brightness when DIM */

/* 0x60-0x6F: a battery. */
#define REMAPPR_SENSOR_BATTERY_LOW_PCT   0x60 /* INT, % at or below which it is low  */
#define REMAPPR_SENSOR_BATTERY_REPORT_MS 0x61 /* INT, ms between readings            */
#define REMAPPR_SENSOR_BATTERY_SHOW      0x62 /* ENUM, REMAPPR_SENSOR_BATTERY_SHOW_* */

/* 0x70-0x7F: a display (display part design §2). */
#define REMAPPR_SENSOR_BRIGHTNESS 0x70 /* INT, % 1..100                         */
#define REMAPPR_SENSOR_INVERT     0x71 /* BOOL, every pixel flipped              */
#define REMAPPR_SENSOR_ROTATION   0x72 /* ENUM, REMAPPR_SENSOR_ROTATION_*        */

/* ---- option codes ------------------------------------------------------------ */
/* LIFT_CUTOFF: the height in tenths of a millimetre, or the calibrated one. */
#define REMAPPR_SENSOR_LIFT_CALIBRATED 0
#define REMAPPR_SENSOR_LIFT_1MM        10
#define REMAPPR_SENSOR_LIFT_2MM        20

/* PERFORMANCE_MODE. */
#define REMAPPR_SENSOR_PERF_HIGH      0 /* high performance */
#define REMAPPR_SENSOR_PERF_LOW_POWER 1
#define REMAPPR_SENSOR_PERF_OFFICE    2
#define REMAPPR_SENSOR_PERF_CORDED    3 /* corded gaming    */

/* AXIS_CURVE (= enum remappr_joy_curve). */
#define REMAPPR_SENSOR_CURVE_LINEAR     0
#define REMAPPR_SENSOR_CURVE_AGGRESSIVE 1
#define REMAPPR_SENSOR_CURVE_RELAXED    2
#define REMAPPR_SENSOR_CURVE_PRECISE    3

/* ROTATION: the content turned clockwise on the panel. */
#define REMAPPR_SENSOR_ROTATION_0   0
#define REMAPPR_SENSOR_ROTATION_90  1
#define REMAPPR_SENSOR_ROTATION_180 2
#define REMAPPR_SENSOR_ROTATION_270 3

/* SLEEP_MODE: what an output shows while the device sleeps. */
#define REMAPPR_SENSOR_SLEEP_OFF 0
#define REMAPPR_SENSOR_SLEEP_DIM 1 /* at SLEEP_DIM_PCT */
#define REMAPPR_SENSOR_SLEEP_ON  2 /* as when awake    */

/* BATTERY_SHOW: when the device shows its charge on its own LEDs / display. */
#define REMAPPR_SENSOR_BATTERY_SHOW_NEVER     0
#define REMAPPR_SENSOR_BATTERY_SHOW_ON_DEMAND 1 /* only from the show-battery key */
#define REMAPPR_SENSOR_BATTERY_SHOW_LOW       2 /* on demand, and when it gets low  */

/* ---- procedures -------------------------------------------------------------- */
/* Lift calibration: phase 1 move over the whole surface (NEXT ends it), phase 2
 * keep moving while the device counts. */
#define REMAPPR_SENSOR_PROC_LIFT_CALIBRATION 0x01
/* Axis calibration (per channel): phase 1 sweep to every edge (NEXT ends it),
 * phase 2 let it rest while the device counts. */
#define REMAPPR_SENSOR_PROC_AXIS_CALIBRATION 0x02

/* ---- metrics ------------------------------------------------------------------ */
#define REMAPPR_SENSOR_METRIC_SURFACE_QUALITY 0x01
#define REMAPPR_SENSOR_METRIC_LIFTED          0x02 /* 0 / 1         */
#define REMAPPR_SENSOR_METRIC_SHUTTER         0x03
#define REMAPPR_SENSOR_METRIC_BRIGHTNESS      0x04 /* average pixel */

/* 0x10-0x1F: an analog channel (read per channel). */
#define REMAPPR_SENSOR_METRIC_RAW        0x10 /* ADC count before the filter  */
#define REMAPPR_SENSOR_METRIC_CAL_MIN    0x11 /* calibrated raw low edge      */
#define REMAPPR_SENSOR_METRIC_CAL_CENTRE 0x12 /* calibrated raw centre        */
#define REMAPPR_SENSOR_METRIC_CAL_MAX    0x13 /* calibrated raw high edge     */
#define REMAPPR_SENSOR_METRIC_FUZZ       0x14 /* noise filter, raw counts     */

/* 0x20-0x2F: a battery. */
#define REMAPPR_SENSOR_METRIC_BATTERY_LEVEL    0x20 /* %, 0..100       */
#define REMAPPR_SENSOR_METRIC_BATTERY_MV       0x21 /* cell millivolts */
#define REMAPPR_SENSOR_METRIC_BATTERY_CHARGING 0x22 /* 0 / 1           */

/* ---- IO kinds (GET_IO): what a part emits (bit7 clear) or accepts (set) ------- */
#define REMAPPR_PART_IO_OUTPUT  0x80
#define REMAPPR_PART_IO_KEY     0x01 /* press / release                    */
#define REMAPPR_PART_IO_ABS     0x02 /* absolute value; a = resolution bits */
#define REMAPPR_PART_IO_REL     0x03 /* relative steps                      */
#define REMAPPR_PART_IO_SWITCH  0x04 /* held position                       */
#define REMAPPR_PART_IO_PIXELS  0x81 /* colour pixels; a = colour order     */
#define REMAPPR_PART_IO_LEVEL   0x82 /* brightness                          */
#define REMAPPR_PART_IO_PULSE   0x83 /* pulse / envelope                    */
#define REMAPPR_PART_IO_DISPLAY 0x84 /* a = width px, b = height px         */

#endif /* DT_BINDINGS_REMAPPR_SENSOR_H_ */
