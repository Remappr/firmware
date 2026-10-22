/*
 * Remappr part registry (docs/sensor-settings-plan.md §5): the well-known ids a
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
 * SPDX-License-Identifier: Apache-2.0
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

/* ---- procedures -------------------------------------------------------------- */
/* Lift calibration: phase 1 move over the whole surface (NEXT ends it), phase 2
 * keep moving while the device counts. */
#define REMAPPR_SENSOR_PROC_LIFT_CALIBRATION 0x01

/* ---- metrics ------------------------------------------------------------------ */
#define REMAPPR_SENSOR_METRIC_SURFACE_QUALITY 0x01
#define REMAPPR_SENSOR_METRIC_LIFTED          0x02 /* 0 / 1         */
#define REMAPPR_SENSOR_METRIC_SHUTTER         0x03
#define REMAPPR_SENSOR_METRIC_BRIGHTNESS      0x04 /* average pixel */

#endif /* DT_BINDINGS_REMAPPR_SENSOR_H_ */
