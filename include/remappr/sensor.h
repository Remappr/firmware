// Pattern check: no GoF pattern (-) — rejected — plain descriptor structs and pure validate/encode functions; the adapter hooks live in sensor_registry.h.
/*
 * Remappr sensor settings — the pure part (docs/sensor-settings-plan.md).
 *
 * A sensor adapter describes what its sensor can do as data: settings (BOOL,
 * INT or ENUM, each under a registry id from <dt-bindings/remappr/sensor.h>),
 * procedures (guided multi-step jobs such as lift calibration) and metrics
 * (live readings). This header holds those descriptors, a procedure's status,
 * one TBL_SENSOR entry, and the pure functions over them: find, check and snap
 * a value, validate a config's entries, and encode every SENSOR-namespace
 * reply. No Zephyr dependency; unit-tested on native_sim (tests/sensor_settings).
 *
 * The Zephyr side (adapter hooks, the registry, the subsystem) is in
 * <remappr/sensor_registry.h>.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_SENSOR_H_
#define REMAPPR_SENSOR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <dt-bindings/remappr/sensor.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Setting types. */
enum remappr_sensor_type {
	REMAPPR_SENSOR_TYPE_BOOL = 1,
	REMAPPR_SENSOR_TYPE_INT  = 2,
	REMAPPR_SENSOR_TYPE_ENUM = 3,
};

/** Units an INT setting is shown in. */
enum remappr_sensor_unit {
	REMAPPR_SENSOR_UNIT_NONE    = 0,
	REMAPPR_SENSOR_UNIT_MS      = 1,
	REMAPPR_SENSOR_UNIT_US      = 2,
	REMAPPR_SENSOR_UNIT_DEG     = 3,
	REMAPPR_SENSOR_UNIT_CPI     = 4,
	REMAPPR_SENSOR_UNIT_PERCENT = 5,
};

/** Setting flags. */
#define REMAPPR_SENSOR_FLAG_ADVANCED        (1U << 0) /* folded away in the UI       */
#define REMAPPR_SENSOR_FLAG_NEEDS_PROCEDURE (1U << 1) /* some options need a result  */
#define REMAPPR_SENSOR_FLAG_PERSONALITY     (1U << 2) /* set by the personality only */

/** Procedure flags. */
#define REMAPPR_SENSOR_PROC_HAS_RESULT (1U << 0) /* a finished run leaves a stored result */

/** Most options an ENUM setting lists. */
#define REMAPPR_SENSOR_OPTIONS_MAX 8U
/** Longest fallback name on the wire. */
#define REMAPPR_SENSOR_NAME_MAX 12U

/** One setting a sensor has. */
struct remappr_sensor_setting {
	uint8_t id;    /* REMAPPR_SENSOR_<setting> */
	uint8_t type;  /* enum remappr_sensor_type */
	uint8_t flags; /* REMAPPR_SENSOR_FLAG_*    */
	uint8_t unit;  /* enum remappr_sensor_unit (INT) */
	/* INT: the range and its step (values are min + k * step). */
	int32_t min;
	int32_t max;
	int32_t step;
	/* ENUM: the option codes, and which of them (bit i = options[i]) need a
	 * stored result of @ref procedure first. */
	uint8_t option_count;
	uint8_t options[REMAPPR_SENSOR_OPTIONS_MAX];
	uint8_t gated_mask;
	uint8_t procedure;
	/** Fallback label for an id the app does not know (ASCII, <= 12). */
	const char *name;
};

/** One procedure a sensor offers. */
struct remappr_sensor_procedure {
	uint8_t id;     /* REMAPPR_SENSOR_PROC_* */
	uint8_t phases; /* 1.. */
	uint8_t flags;  /* REMAPPR_SENSOR_PROC_* flags */
	const char *name;
};

/** One live reading a sensor reports. */
struct remappr_sensor_metric {
	uint8_t id;  /* REMAPPR_SENSOR_METRIC_* */
	int32_t max; /* the most it reads, for a meter */
};

/** What a sensor is and what it can do. Constant: the adapter's tables. */
struct remappr_sensor_desc {
	const char *name; /* the part, e.g. "PAW3395" */
	uint8_t cls;      /* REMAPPR_SENSOR_CLASS_*   */
	uint16_t model_id;
	const struct remappr_sensor_setting *settings;
	uint8_t setting_count;
	const struct remappr_sensor_procedure *procedures;
	uint8_t procedure_count;
	const struct remappr_sensor_metric *metrics;
	uint8_t metric_count;
};

/** Procedure steps (RUN_PROCEDURE). */
enum remappr_sensor_step {
	REMAPPR_SENSOR_STEP_BEGIN  = 0, /* start phase 1                         */
	REMAPPR_SENSOR_STEP_NEXT   = 1, /* end the current phase, go to the next */
	REMAPPR_SENSOR_STEP_CANCEL = 2, /* stop, keep the stored result          */
	REMAPPR_SENSOR_STEP_RESET  = 3, /* forget the stored result              */
};

/** Procedure states. */
enum remappr_sensor_state {
	REMAPPR_SENSOR_STATE_IDLE    = 0,
	REMAPPR_SENSOR_STATE_RUNNING = 1,
	REMAPPR_SENSOR_STATE_DONE    = 2,
	REMAPPR_SENSOR_STATE_FAILED  = 3,
};

/** Procedure results (status byte when DONE or FAILED). */
#define REMAPPR_SENSOR_RESULT_OK      0U
#define REMAPPR_SENSOR_RESULT_FAILED  1U /* the procedure could not complete (e.g. the surface) */

/** Status flags (struct remappr_sensor_status.flags). */
#define REMAPPR_SENSOR_STATUS_HAS_RESULT (1U << 0) /* a result is stored: gated options take */

/** A procedure's progress (GET_PROCEDURE_STATUS / RUN_PROCEDURE reply). */
struct remappr_sensor_status {
	uint8_t state;     /* enum remappr_sensor_state */
	uint8_t phase;     /* 1.. while running, else 0 */
	uint16_t progress; /* counted so far in this phase (0 when it does not count) */
	uint16_t total;    /* what the phase counts to (0 when it does not count)     */
	uint8_t result;    /* REMAPPR_SENSOR_RESULT_* once DONE or FAILED            */
	uint8_t flags;     /* REMAPPR_SENSOR_STATUS_*; the subsystem sets them from the
			    * adapter's has_result, the adapter leaves them 0          */
};

/** One TBL_SENSOR entry: a setting's value for one sensor. */
struct remappr_sensor_entry {
	uint8_t sensor; /* index among the device's sensors */
	uint8_t id;     /* REMAPPR_SENSOR_<setting>         */
	int32_t value;
};

/* ---- values -------------------------------------------------------------------- */

/** The setting with @p id in @p desc, or NULL. */
const struct remappr_sensor_setting *
remappr_sensor_setting_find(const struct remappr_sensor_desc *desc, uint8_t id);

/** The position of @p id in @p desc's settings, or -1. */
int remappr_sensor_setting_index(const struct remappr_sensor_desc *desc, uint8_t id);

/** The procedure with @p id in @p desc, or NULL. */
const struct remappr_sensor_procedure *
remappr_sensor_procedure_find(const struct remappr_sensor_desc *desc, uint8_t id);

/**
 * Is @p value one @p s can take? BOOL: 0 or 1; INT: inside min..max; ENUM: one
 * of the options. @return 0, or -EINVAL.
 */
int remappr_sensor_value_check(const struct remappr_sensor_setting *s, int32_t value);

/** @p value rounded to @p s's step (INT; nearest, from min) and clamped to its
 *  range; any other type unchanged. */
int32_t remappr_sensor_value_snap(const struct remappr_sensor_setting *s, int32_t value);

/** Does @p value (an ENUM option) need @p s's procedure result first? */
bool remappr_sensor_value_gated(const struct remappr_sensor_setting *s, int32_t value);

/**
 * Check a config's TBL_SENSOR entries against the sensors present (@p sensors,
 * @p sensor_count, in index order): each names a sensor that exists and a
 * setting its adapter lists, not one the personality owns, with a value the
 * setting takes, and no (sensor, setting) twice.
 * @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_REFERENCE (no such sensor) or
 *         REMAPPR_CONFIG_ERR_BOUNDS (the rest).
 */
int remappr_sensor_entries_check(const struct remappr_sensor_entry *entries,
				 uint16_t count,
				 const struct remappr_sensor_desc *const *sensors,
				 uint8_t sensor_count);

/* ---- SENSOR-namespace replies (plan §3; little-endian) ------------------------------
 * Each writes one reply body into @p buf and its length into *@p len.
 * @return 0, or -ENOSPC when @p cap cannot hold it.
 */

/** GET_SENSORS from @p first: u8 ver | u8 total | u8 n | n x {u8 index | u8 class
 *  | u16 model_id | u8 settings | u8 procedures | u8 metrics | u8 name_len |
 *  name}. As many as fit @p cap (at least one when @p first < total). */
int remappr_sensor_enc_sensors(const struct remappr_sensor_desc *const *sensors,
			       uint8_t count, uint8_t first, uint8_t *buf, size_t cap,
			       uint16_t *len);

/** GET_SETTING: u8 ver | u8 id | u8 type | u8 flags | u8 unit | i32 value |
 *  i32 default, then INT: i32 min | i32 max | i32 step; ENUM: u8 n | n x u8 code
 *  | u8 gated_mask | u8 procedure; then u8 name_len | name. */
int remappr_sensor_enc_setting(const struct remappr_sensor_setting *s, int32_t value,
			       int32_t dflt, uint8_t *buf, size_t cap, uint16_t *len);

/** GET_PROCEDURE: u8 ver | u8 id | u8 phases | u8 flags | u8 name_len | name. */
int remappr_sensor_enc_procedure(const struct remappr_sensor_procedure *p,
				 uint8_t *buf, size_t cap, uint16_t *len);

/** RUN_PROCEDURE / GET_PROCEDURE_STATUS: u8 ver | u8 state | u8 phase |
 *  u16 progress | u16 total | u8 result | u8 flags. */
int remappr_sensor_enc_status(const struct remappr_sensor_status *st, uint8_t *buf,
			      size_t cap, uint16_t *len);

/** GET_METRICS: u8 ver | u8 n | n x {u8 id | i32 value | i32 max}, @p values in
 *  @p desc's metric order. */
int remappr_sensor_enc_metrics(const struct remappr_sensor_desc *desc,
			       const int32_t *values, uint8_t *buf, size_t cap,
			       uint16_t *len);

/** SET_SETTING reply: i32 applied. */
int remappr_sensor_enc_applied(int32_t applied, uint8_t *buf, size_t cap,
			       uint16_t *len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SENSOR_H_ */
