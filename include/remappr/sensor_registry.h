// Pattern check: Adapter (Tier 1) — applied — each sensor driver's own API is adapted to one remappr_sensor_api the subsystem drives, so drivers stay unchanged and every sensor looks the same to the framework.
/*
 * Remappr sensor registry and subsystem (docs/sensor-settings-plan.md §6) — the
 * Zephyr side of <remappr/sensor.h>.
 *
 * A sensor adapter (drivers/input/remappr_<part>_sensor.c) registers one entry
 * per sensor instance with REMAPPR_SENSOR_DEFINE: the descriptor (its tables),
 * the driver device, the hooks below that map registry ids onto the driver's
 * own calls, and the board's remappr,setting-defaults. Nothing else names a
 * part. Sensors are indexed in link order (the entries' names, sorted).
 *
 * The subsystem (subsys/remappr/sensor) then, for every sensor:
 *   - settles it once the adapter says it is ready: reads each setting's value
 *     as the default, applies the board's remappr,setting-defaults over it, and
 *     applies the active config's TBL_SENSOR entries (held until then);
 *   - validates a config's TBL_SENSOR before it is committed, and applies it
 *     when it is (a setting the config leaves out goes back to its default);
 *   - serves the SENSOR namespace: live SET_SETTING values last until the next
 *     COMMIT; procedure results are stored per unit and restored at start;
 *   - lets the personality drive the settings it owns (RESOLUTION, READ_PERIOD)
 *     through remappr_sensor_set().
 * Call everything from one thread (the one that owns the control plane); the
 * settle retry runs on the system work queue under the subsystem's lock.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_SENSOR_REGISTRY_H_
#define REMAPPR_SENSOR_REGISTRY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/iterable_sections.h>

#include <remappr/sensor.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_control;

/**
 * What an adapter does for the subsystem. @ref ready, @ref get and @ref set are
 * required; the rest may be NULL when the descriptor lists no procedure or no
 * metric. Each returns 0 or a negative errno: -EINVAL for an id, value or step
 * the adapter refuses, -EAGAIN while the sensor cannot do it yet, another
 * negative value for a bus or state failure.
 */
struct remappr_sensor_api {
	/** True once @ref get answers for every setting (the sensor is up). */
	bool (*ready)(const struct device *dev);
	/** The value setting @p id has now. */
	int (*get)(const struct device *dev, uint8_t id, int32_t *value);
	/** Set @p id (checked and snapped to the descriptor already); *@p applied
	 *  is what the hardware took. May be called before @ref ready: the
	 *  adapter keeps the value and the sensor takes it as it comes up. */
	int (*set)(const struct device *dev, uint8_t id, int32_t value, int32_t *applied);
	/** Take step @p step of procedure @p proc; *@p st is its status after. */
	int (*run)(const struct device *dev, uint8_t proc, uint8_t step,
		   struct remappr_sensor_status *st);
	/** Procedure @p proc's status now. */
	int (*status)(const struct device *dev, uint8_t proc, struct remappr_sensor_status *st);
	/** One reading per descriptor metric, in its order. */
	int (*metrics)(const struct device *dev, int32_t *values);
	/** Procedure @p proc's stored result, or -ENOENT: @return its length. */
	int (*result_export)(const struct device *dev, uint8_t proc, uint8_t *buf, size_t cap);
	/** Restore a result exported earlier (NULL / 0 forgets it). */
	int (*result_import)(const struct device *dev, uint8_t proc, const uint8_t *buf,
			     size_t len);
	/** Does procedure @p proc have a result (so its gated options are valid)? */
	bool (*has_result)(const struct device *dev, uint8_t proc);
};

/** One registered sensor. Constant: lives in flash. */
struct remappr_sensor {
	const struct remappr_sensor_desc *desc;
	const struct device *dev;
	const struct remappr_sensor_api *api;
	/** The board's remappr,setting-defaults: id, value pairs. */
	const int32_t *defaults;
	uint8_t default_count; /* cells (2 per pair) */
};

/**
 * Register a sensor. Place at file scope in an adapter, once per instance:
 *
 *     REMAPPR_SENSOR_DEFINE(paw3395_sensor_0,
 *             .desc = &paw3395_desc,
 *             .dev = DEVICE_DT_INST_GET(0),
 *             .api = &paw3395_sensor_api);
 */
#define REMAPPR_SENSOR_DEFINE(_name, ...)                                                          \
	static const STRUCT_SECTION_ITERABLE(remappr_sensor, _name) = {__VA_ARGS__}

/** Start the subsystem: restore stored procedure results and settle every
 *  sensor that is ready (the rest settle as they come up). Idempotent. */
int remappr_sensor_start(void);

/** Sensors registered. */
uint8_t remappr_sensor_count(void);

/** The sensor at @p index, or NULL. */
const struct remappr_sensor *remappr_sensor_at(uint8_t index);

/** The index of the first sensor of class @p cls that lists setting @p id, or
 *  -ENOENT. */
int remappr_sensor_find(uint8_t cls, uint8_t id);

/**
 * Set @p id on sensor @p index for the personality or the image itself (a
 * PERSONALITY setting such as RESOLUTION, or any other): checked and snapped
 * to the descriptor, applied at once, not a live value and not a default.
 * @return 0, -ENOENT (no such sensor or setting), -EINVAL (out of range), or
 *         the adapter's error.
 */
int remappr_sensor_set(uint8_t index, uint8_t id, int32_t value, int32_t *applied);

/**
 * Check a config's TBL_SENSOR against the sensors present
 * (remappr_sensor_entries_check). @return REMAPPR_CONFIG_OK or a negative
 * remappr_config_result.
 */
int remappr_sensor_config_check(const uint8_t *blob, size_t len);

/**
 * Apply a committed config's TBL_SENSOR, or (@p blob NULL) the defaults. Ends
 * every live value. A sensor not settled yet applies it when it does.
 * @return REMAPPR_CONFIG_OK or a negative remappr_config_result.
 */
int remappr_sensor_config_apply(const uint8_t *blob, size_t len);

/** Wire the SENSOR namespace into @p c (no-op without sensors). */
void remappr_sensor_control_wire(struct remappr_control *c);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SENSOR_REGISTRY_H_ */
