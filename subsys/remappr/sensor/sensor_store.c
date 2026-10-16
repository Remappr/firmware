// Pattern check: no GoF pattern (-) — rejected — settings load/save of opaque per-unit blobs, keyed by sensor and procedure.
/*
 * Remappr sensor subsystem — procedure results kept per unit (sensor-settings
 * plan §2): a finished lift calibration belongs to this sensor on this
 * surface, never to a config, so it lives in the settings store under
 * remappr/sensor/<index>/<procedure id> as the adapter exported it, and goes
 * back to the adapter at start. Without CONFIG_SETTINGS a result lasts until
 * the unit restarts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "sensor_internal.h"

LOG_MODULE_DECLARE(remappr_sensor);

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define SUBTREE "remappr/sensor"
#define KEY_LEN sizeof(SUBTREE "/255/255")

static void key_of(char *key, uint8_t i, uint8_t proc)
{
	snprintf(key, KEY_LEN, SUBTREE "/%u/%u", i, proc);
}

/* "<index>/<procedure>" into its two numbers; false for anything else. */
static bool parse_key(const char *key, uint8_t *i, uint8_t *proc)
{
	char *end = NULL;
	const unsigned long a = strtoul(key, &end, 10);

	if (end == key || *end != '/') {
		return false;
	}

	const char *second = end + 1;
	const unsigned long b = strtoul(second, &end, 10);

	if (end == second || *end != '\0' || a > UINT8_MAX || b > UINT8_MAX) {
		return false;
	}
	*i = (uint8_t)a;
	*proc = (uint8_t)b;
	return true;
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		   void *param)
{
	uint8_t buf[CONFIG_REMAPPR_SENSOR_RESULT_MAX];
	uint8_t i = 0;
	uint8_t proc = 0;

	ARG_UNUSED(param);
	if (!parse_key(key, &i, &proc) || len > sizeof(buf)) {
		return 0;
	}

	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const ssize_t n = read_cb(cb_arg, buf, len);

	if (sensor == NULL || sensor->api->result_import == NULL || n != (ssize_t)len) {
		return 0;
	}
	if (sensor->api->result_import(sensor->dev, proc, buf, len) != 0) {
		LOG_WRN("%s: stored result of procedure %u refused", sensor->desc->name, proc);
	}
	return 0;
}

void sensor_store_load(void)
{
	int err = settings_subsys_init();

	if (err == 0) {
		err = settings_load_subtree_direct(SUBTREE, load_cb, NULL);
	}
	if (err != 0) {
		LOG_WRN("Sensor results not loaded (%d)", err);
	}
}

void sensor_store_save(uint8_t i, uint8_t proc)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	uint8_t buf[CONFIG_REMAPPR_SENSOR_RESULT_MAX];
	char key[KEY_LEN];

	if (sensor->api->result_export == NULL) {
		return;
	}

	const int n = sensor->api->result_export(sensor->dev, proc, buf, sizeof(buf));

	if (n < 0) {
		LOG_WRN("%s: result of procedure %u not exported (%d)", sensor->desc->name,
			proc, n);
		return;
	}
	key_of(key, i, proc);

	const int err = settings_save_one(key, buf, (size_t)n);

	if (err != 0) {
		LOG_WRN("%s: result of procedure %u not stored (%d)", sensor->desc->name, proc,
			err);
	}
}

void sensor_store_forget(uint8_t i, uint8_t proc)
{
	char key[KEY_LEN];

	key_of(key, i, proc);

	const int err = settings_delete(key);

	if (err != 0) {
		LOG_WRN("Sensor %u: result of procedure %u not forgotten (%d)", i, proc, err);
	}
}

#else /* !CONFIG_SETTINGS */

void sensor_store_load(void)
{
}

void sensor_store_save(uint8_t i, uint8_t proc)
{
	ARG_UNUSED(i);
	ARG_UNUSED(proc);
}

void sensor_store_forget(uint8_t i, uint8_t proc)
{
	ARG_UNUSED(i);
	ARG_UNUSED(proc);
}

#endif /* CONFIG_SETTINGS */
