// Pattern check: no GoF pattern (-) — rejected — plain descriptor structs and pure validate/encode functions; the adapter hooks live in part_registry.h.
/*
 * Remappr parts — the pure side of the one interface every hardware addon
 * implements (docs/plans/sensor-settings-plan.md; the part model generalizes it to
 * every addon kind).
 *
 * A part is one piece of hardware (a motion sensor today; matrices, encoders,
 * analog axes, LEDs and the rest join it). Its adapter describes what it can
 * do as data: settings (BOOL, INT or ENUM, each under a registry id from
 * <dt-bindings/remappr/sensor.h>), procedures (guided multi-step jobs such as
 * lift calibration) and metrics (live readings). This header holds those
 * descriptors, a procedure's status, one config entry, and the pure functions
 * over them: find, check and snap a value, validate a config's entries, and
 * encode every reply of the namespace the parts are served under (SENSOR on
 * the wire for now). No Zephyr dependency; unit-tested on native_sim
 * (tests/part_settings).
 *
 * The Zephyr side (adapter hooks, the registry, the subsystem) is in
 * <remappr/part_registry.h>.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PART_H_
#define REMAPPR_PART_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <dt-bindings/remappr/sensor.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Setting types. */
enum remappr_part_type {
	REMAPPR_PART_TYPE_BOOL = 1,
	REMAPPR_PART_TYPE_INT  = 2,
	REMAPPR_PART_TYPE_ENUM = 3,
};

/** Units an INT setting is shown in. */
enum remappr_part_unit {
	REMAPPR_PART_UNIT_NONE    = 0,
	REMAPPR_PART_UNIT_MS      = 1,
	REMAPPR_PART_UNIT_US      = 2,
	REMAPPR_PART_UNIT_DEG     = 3,
	REMAPPR_PART_UNIT_CPI     = 4,
	REMAPPR_PART_UNIT_PERCENT = 5,
};

/** Setting flags. */
#define REMAPPR_PART_FLAG_ADVANCED        (1U << 0) /* folded away in the UI       */
#define REMAPPR_PART_FLAG_NEEDS_PROCEDURE (1U << 1) /* some options need a result  */
#define REMAPPR_PART_FLAG_PERSONALITY     (1U << 2) /* set by the personality only */
#define REMAPPR_PART_FLAG_PER_CHANNEL     (1U << 3) /* one value per channel       */

/** Procedure flags. */
#define REMAPPR_PART_PROC_HAS_RESULT  (1U << 0) /* a finished run leaves a stored result */
#define REMAPPR_PART_PROC_PER_CHANNEL (1U << 1) /* runs on one channel (or every one)    */

/** Channel argument meaning "every channel" (RUN_PROCEDURE). */
#define REMAPPR_PART_CH_ALL 0xFFU

/** Most options an ENUM setting lists. */
#define REMAPPR_PART_OPTIONS_MAX 8U
/** Longest fallback name on the wire. */
#define REMAPPR_PART_NAME_MAX 12U

/** One setting a sensor has. */
struct remappr_part_setting {
	uint8_t id;    /* REMAPPR_SENSOR_<setting> */
	uint8_t type;  /* enum remappr_part_type */
	uint8_t flags; /* REMAPPR_PART_FLAG_*    */
	uint8_t unit;  /* enum remappr_part_unit (INT) */
	/* INT: the range and its step (values are min + k * step). */
	int32_t min;
	int32_t max;
	int32_t step;
	/* ENUM: the option codes, and which of them (bit i = options[i]) need a
	 * stored result of @ref procedure first. */
	uint8_t option_count;
	uint8_t options[REMAPPR_PART_OPTIONS_MAX];
	uint8_t gated_mask;
	uint8_t procedure;
	/** Fallback label for an id the app does not know (ASCII, <= 12). */
	const char *name;
};

/** The "In sleep" setting of an output that can only be on or off (a GPIO LED):
 *  REMAPPR_SENSOR_SLEEP_OFF (the default) or _ON. @p _flags: e.g. PER_CHANNEL. */
#define REMAPPR_PART_SETTING_SLEEP_ON_OFF(_flags)                                                  \
	{                                                                                          \
		.id = REMAPPR_SENSOR_SLEEP_MODE, .type = REMAPPR_PART_TYPE_ENUM, .flags = (_flags), \
		.option_count = 2U, .options = {REMAPPR_SENSOR_SLEEP_OFF, REMAPPR_SENSOR_SLEEP_ON}, \
		.name = "In sleep",                                                                \
	}

/** The "In sleep" settings of an output that can dim (strips, displays): the
 *  mode (off, the default / dim / on) and the dim level in percent. */
#define REMAPPR_PART_SETTINGS_SLEEP_DIM(_flags)                                                    \
	{                                                                                          \
		.id = REMAPPR_SENSOR_SLEEP_MODE, .type = REMAPPR_PART_TYPE_ENUM, .flags = (_flags), \
		.option_count = 3U,                                                                \
		.options = {REMAPPR_SENSOR_SLEEP_OFF, REMAPPR_SENSOR_SLEEP_DIM,                    \
			    REMAPPR_SENSOR_SLEEP_ON},                                              \
		.name = "In sleep",                                                                \
	},                                                                                         \
	{                                                                                          \
		.id = REMAPPR_SENSOR_SLEEP_DIM_PCT, .type = REMAPPR_PART_TYPE_INT,                 \
		.flags = (_flags), .unit = REMAPPR_PART_UNIT_PERCENT, .min = 1, .max = 100,        \
		.step = 1, .name = "Sleep dim",                                                    \
	}

/** One procedure a sensor offers. */
struct remappr_part_procedure {
	uint8_t id;     /* REMAPPR_SENSOR_PROC_* */
	uint8_t phases; /* 1.. */
	uint8_t flags;  /* REMAPPR_PART_PROC_* flags */
	const char *name;
};

/** One live reading a sensor reports. */
struct remappr_part_metric {
	uint8_t id;  /* REMAPPR_SENSOR_METRIC_* */
	int32_t max; /* the most it reads, for a meter */
};

/** GET_IO flags bit common to every input kind: these channels can wake the
 *  device from sleep; @ref remappr_part_io.b then holds the worst wake latency
 *  in ms (0 = immediate). The kind-specific flags use bits 0..6. */
#define REMAPPR_PART_IO_F_WAKE 0x80U

/** One run of channels a part emits or accepts (GET_IO). */
struct remappr_part_io {
	uint8_t kind;     /* REMAPPR_PART_IO_*            */
	uint8_t first_ch;
	uint8_t count;
	uint8_t flags;    /* kind-specific, + IO_F_WAKE   */
	uint16_t a;       /* kind-specific (registry)     */
	uint16_t b;       /* kind-specific; input + IO_F_WAKE: wake latency ms */
};

/** What a part is and what it can do. Constant: the adapter's tables. */
struct remappr_part_desc {
	const char *name; /* the part, e.g. "PAW3395" */
	uint8_t cls;      /* REMAPPR_SENSOR_CLASS_*   */
	uint16_t model_id;
	uint8_t channels; /* same units it carries; 0 reads as 1 */
	const struct remappr_part_io *io;
	uint8_t io_count;
	const struct remappr_part_setting *settings;
	uint8_t setting_count;
	const struct remappr_part_procedure *procedures;
	uint8_t procedure_count;
	const struct remappr_part_metric *metrics;
	uint8_t metric_count;
};

/** Procedure steps (RUN_PROCEDURE). */
enum remappr_part_step {
	REMAPPR_PART_STEP_BEGIN  = 0, /* start phase 1                         */
	REMAPPR_PART_STEP_NEXT   = 1, /* end the current phase, go to the next */
	REMAPPR_PART_STEP_CANCEL = 2, /* stop, keep the stored result          */
	REMAPPR_PART_STEP_RESET  = 3, /* forget the stored result              */
	REMAPPR_PART_STEP_UNDO   = 4, /* back to the result before the last
				       * finish, RESET or UNDO                 */
};

/** Procedure states. */
enum remappr_part_state {
	REMAPPR_PART_STATE_IDLE    = 0,
	REMAPPR_PART_STATE_RUNNING = 1,
	REMAPPR_PART_STATE_DONE    = 2,
	REMAPPR_PART_STATE_FAILED  = 3,
};

/** Procedure results (status byte when DONE or FAILED). */
#define REMAPPR_PART_RESULT_OK      0U
#define REMAPPR_PART_RESULT_FAILED  1U /* the procedure could not complete (e.g. the surface) */

/** Status flags (struct remappr_part_status.flags). */
#define REMAPPR_PART_STATUS_HAS_RESULT (1U << 0) /* a result is stored: gated options take */

/** A procedure's progress (GET_PROCEDURE_STATUS / RUN_PROCEDURE reply). */
struct remappr_part_status {
	uint8_t state;     /* enum remappr_part_state */
	uint8_t phase;     /* 1.. while running, else 0 */
	uint16_t progress; /* counted so far in this phase (0 when it does not count) */
	uint16_t total;    /* what the phase counts to (0 when it does not count)     */
	uint8_t result;    /* REMAPPR_PART_RESULT_* once DONE or FAILED            */
	uint8_t flags;     /* REMAPPR_PART_STATUS_*; the subsystem sets them from the
			    * adapter's has_result, the adapter leaves them 0          */
};

/** One TBL_PART entry: a setting's value for one part (and channel). */
struct remappr_part_entry {
	uint8_t sensor; /* index among the device's parts      */
	uint8_t id;     /* REMAPPR_SENSOR_<setting>            */
	uint8_t ch;     /* channel; 0 unless PER_CHANNEL       */
	int32_t value;
};

/** Most suggestions a finished procedure returns (GET_PROCEDURE_RESULT). */
#define REMAPPR_PART_SUGGEST_MAX 8U

/** One suggested setting value (GET_PROCEDURE_RESULT). */
struct remappr_part_suggestion {
	uint8_t id;
	int32_t value;
};

/** @p desc's channel count (at least 1). */
static inline uint8_t remappr_part_channels(const struct remappr_part_desc *desc)
{
	return (desc->channels == 0U) ? 1U : desc->channels;
}

/** Does setting @p s take a value per channel? */
static inline bool remappr_part_per_channel(const struct remappr_part_setting *s)
{
	return (s->flags & REMAPPR_PART_FLAG_PER_CHANNEL) != 0U;
}

/* ---- values -------------------------------------------------------------------- */

/** The setting with @p id in @p desc, or NULL. */
const struct remappr_part_setting *
remappr_part_setting_find(const struct remappr_part_desc *desc, uint8_t id);

/** The position of @p id in @p desc's settings, or -1. */
int remappr_part_setting_index(const struct remappr_part_desc *desc, uint8_t id);

/** The procedure with @p id in @p desc, or NULL. */
const struct remappr_part_procedure *
remappr_part_procedure_find(const struct remappr_part_desc *desc, uint8_t id);

/**
 * Is @p value one @p s can take? BOOL: 0 or 1; INT: inside min..max; ENUM: one
 * of the options. @return 0, or -EINVAL.
 */
int remappr_part_value_check(const struct remappr_part_setting *s, int32_t value);

/** @p value rounded to @p s's step (INT; nearest, from min) and clamped to its
 *  range; any other type unchanged. */
int32_t remappr_part_value_snap(const struct remappr_part_setting *s, int32_t value);

/** Does @p value (an ENUM option) need @p s's procedure result first? */
bool remappr_part_value_gated(const struct remappr_part_setting *s, int32_t value);

/**
 * Check a config's TBL_PART entries against the parts present (@p sensors,
 * @p sensor_count, in index order): each names a part that exists and a
 * setting its adapter lists, not one the personality owns, a channel the part
 * has (and 0 unless the setting is PER_CHANNEL), with a value the setting
 * takes, and no (part, setting, channel) twice.
 * @return REMAPPR_CONFIG_OK, REMAPPR_CONFIG_ERR_REFERENCE (no such sensor) or
 *         REMAPPR_CONFIG_ERR_BOUNDS (the rest).
 */
int remappr_part_entries_check(const struct remappr_part_entry *entries,
				 uint16_t count,
				 const struct remappr_part_desc *const *sensors,
				 uint8_t sensor_count);

/** The descriptor of part @p index (< the sensor count given with it). */
typedef const struct remappr_part_desc *(*remappr_part_desc_at_fn)(const void *ctx,
								    uint8_t index);

/** remappr_part_entries_check with the parts read through @p desc_at (given
 *  @p ctx) instead of an array, for a caller that holds no such array. */
int remappr_part_entries_check_at(const struct remappr_part_entry *entries, uint16_t count,
				  remappr_part_desc_at_fn desc_at, const void *ctx,
				  uint8_t sensor_count);

/* ---- PART-namespace replies (ns_version 1; little-endian) ---------------------------
 * Each writes one reply body into @p buf and its length into *@p len.
 * @return 0, or -ENOSPC when @p cap cannot hold it.
 */

/** GET_PARTS from @p first: u8 ver(=2) | u8 total | u8 n | n x {u8 index |
 *  u8 class | u16 model_id | u8 channels | u8 settings | u8 procedures |
 *  u8 metrics | u8 io | u8 name_len | name}. As many as fit @p cap (at least
 *  one when @p first < total). */
int remappr_part_enc_sensors(const struct remappr_part_desc *const *sensors,
			       uint8_t count, uint8_t first, uint8_t *buf, size_t cap,
			       uint16_t *len);

/** GET_SETTING: u8 ver(=2) | u8 id | u8 type | u8 flags | u8 unit | u8 ch |
 *  i32 value | i32 default, then INT: i32 min | i32 max | i32 step; ENUM: u8 n
 *  | n x u8 code | u8 gated_mask | u8 procedure; then u8 name_len | name. */
int remappr_part_enc_setting(const struct remappr_part_setting *s, uint8_t ch,
			       int32_t value, int32_t dflt, uint8_t *buf, size_t cap,
			       uint16_t *len);

/** GET_IO from @p first: u8 ver | u8 total | u8 n | n x {u8 kind | u8 first_ch |
 *  u8 count | u8 flags | u16 a | u16 b}. As many as fit @p cap. */
int remappr_part_enc_io(const struct remappr_part_desc *desc, uint8_t first,
			  uint8_t *buf, size_t cap, uint16_t *len);

/** GET_PROCEDURE_RESULT: u8 ver | u8 n | n x {u8 setting_id | i32 value}. */
int remappr_part_enc_suggestions(const struct remappr_part_suggestion *sg, uint8_t n,
				   uint8_t *buf, size_t cap, uint16_t *len);

/** GET_PROCEDURE: u8 ver | u8 id | u8 phases | u8 flags | u8 name_len | name. */
int remappr_part_enc_procedure(const struct remappr_part_procedure *p,
				 uint8_t *buf, size_t cap, uint16_t *len);

/** RUN_PROCEDURE / GET_PROCEDURE_STATUS: u8 ver | u8 state | u8 phase |
 *  u16 progress | u16 total | u8 result | u8 flags. */
int remappr_part_enc_status(const struct remappr_part_status *st, uint8_t *buf,
			      size_t cap, uint16_t *len);

/** GET_METRICS: u8 ver | u8 n | n x {u8 id | i32 value | i32 max}, @p values in
 *  @p desc's metric order. */
int remappr_part_enc_metrics(const struct remappr_part_desc *desc,
			       const int32_t *values, uint8_t *buf, size_t cap,
			       uint16_t *len);

/** SET_SETTING reply: i32 applied. */
int remappr_part_enc_applied(int32_t applied, uint8_t *buf, size_t cap,
			       uint16_t *len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PART_H_ */
