// Pattern check: Template Method (Tier 1) — applied — one macro-generated output adapter (state + get/set/power) parameterised by the output's apply-percent hook, so every dimmable output shares it.
/*
 * Remappr dimmable output parts (sleep / wake design, phase 2).
 *
 * An output that can dim (an LED strip, a display) is a part with the "In
 * sleep" settings: SLEEP_MODE (off, the default / dim / on) and SLEEP_DIM_PCT.
 * The device power level and those settings give one brightness percent
 * (remappr_power_output_pct); the output only has to take that percent.
 *
 *     static void my_apply(uint8_t pct) { ... }
 *     REMAPPR_PART_OUTPUT_DEFINE(my_part, "RGB", REMAPPR_SENSOR_CLASS_LED_STRIP,
 *                                NULL, my_apply);
 *
 * One instance per output; the settings are held in RAM by the adapter (the
 * part subsystem persists them through the config's TBL_PART like any other).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PART_OUTPUT_H_
#define REMAPPR_PART_OUTPUT_H_

#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#include <remappr/part_registry.h>
#include <remappr/power.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One dimmable output's state: its settings and the level it is at. */
struct remappr_part_output_state {
	struct remappr_power_output sleep;
	enum remappr_power_level level;
	bool inited;
	void (*apply)(uint8_t pct);
	/** Instead of @ref apply, for an output with several instances: called
	 *  with @ref user. */
	void (*apply_to)(void *user, uint8_t pct);
	void *user;
};

/** The output's settings, initialised on first use (off in sleep, 20 % dim). */
struct remappr_power_output *remappr_part_output_sleep(struct remappr_part_output_state *st);

/** Hand the output the percent its level and settings give. */
void remappr_part_output_apply(struct remappr_part_output_state *st);

/** The adapter hooks, over @p st. */
int remappr_part_output_get(struct remappr_part_output_state *st, uint8_t id, int32_t *value);
int remappr_part_output_set(struct remappr_part_output_state *st, uint8_t id, int32_t value,
			    int32_t *applied);
int remappr_part_output_power(struct remappr_part_output_state *st,
			      enum remappr_power_level level);

/**
 * Register a dimmable output as a part named @p _label of class @p _cls on
 * device @p _dev (NULL when the output has none of its own). @p _apply takes
 * the brightness percent (0 = dark, 100 = as awake); it is called from the
 * thread that sets a setting or changes the power level.
 */
#define REMAPPR_PART_OUTPUT_DEFINE(_name, _label, _cls, _dev, _apply)                              \
	static struct remappr_part_output_state _name##_st = {.apply = (_apply)};                  \
	static const struct remappr_part_setting _name##_settings[] = {                            \
		REMAPPR_PART_SETTINGS_SLEEP_DIM(0U),                                               \
	};                                                                                         \
	REMAPPR_PART_SETTINGS_FIT(_name##_settings);                                               \
	static const struct remappr_part_desc _name##_desc = {                                     \
		.name = (_label),                                                                  \
		.cls = (_cls),                                                                     \
		.settings = _name##_settings,                                                      \
		.setting_count = ARRAY_SIZE(_name##_settings),                                     \
	};                                                                                         \
	static bool _name##_ready(const struct device *dev)                                        \
	{                                                                                          \
		ARG_UNUSED(dev);                                                                   \
		return true;                                                                       \
	}                                                                                          \
	static int _name##_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)   \
	{                                                                                          \
		ARG_UNUSED(dev);                                                                   \
		ARG_UNUSED(ch);                                                                    \
		return remappr_part_output_get(&_name##_st, id, value);                            \
	}                                                                                          \
	static int _name##_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value,    \
			       int32_t *applied)                                                   \
	{                                                                                          \
		ARG_UNUSED(dev);                                                                   \
		ARG_UNUSED(ch);                                                                    \
		return remappr_part_output_set(&_name##_st, id, value, applied);                   \
	}                                                                                          \
	static int _name##_power(const struct device *dev, enum remappr_power_level level)         \
	{                                                                                          \
		ARG_UNUSED(dev);                                                                   \
		return remappr_part_output_power(&_name##_st, level);                              \
	}                                                                                          \
	static const struct remappr_part_api _name##_api = {                                       \
		.ready = _name##_ready,                                                            \
		.get = _name##_get,                                                                \
		.set = _name##_set,                                                                \
		.power = _name##_power,                                                            \
	};                                                                                         \
	REMAPPR_PART_DEFINE(_name, .desc = &_name##_desc, .dev = (_dev), .api = &_name##_api)

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PART_OUTPUT_H_ */
