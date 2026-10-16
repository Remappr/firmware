// Pattern check: no GoF pattern (-) — rejected — a registry walk plus settle/apply steps over the adapters' tables; the Adapter is the api struct in sensor_registry.h.
/*
 * Remappr sensor subsystem — the registry, settling, the config's TBL_SENSOR
 * and the personality's settings (docs/sensor-settings-plan.md §4, §4b, §6).
 *
 * What a setting holds, lowest first: the hardware's value at settle, the
 * board's remappr,setting-defaults (together: its default), the active
 * config's TBL_SENSOR entry, a live SET_SETTING until the next COMMIT.
 * PERSONALITY settings (RESOLUTION, READ_PERIOD) belong to the personality
 * alone: no default, no entry, no live value.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/config_blob.h>
#include <remappr/sensor_registry.h>

#if defined(CONFIG_REMAPPR_MODULE_MGR)
#include <remappr/module_mgr.h>
#endif

#include "sensor_internal.h"

LOG_MODULE_REGISTER(remappr_sensor, LOG_LEVEL_INF);

/* The section the linker builds from every REMAPPR_SENSOR_DEFINE. */
extern const struct remappr_sensor _remappr_sensor_list_start[];
extern const struct remappr_sensor _remappr_sensor_list_end[];

/* Settle retries: quick while sensors power up, then slow. */
#define SETTLE_FAST_MS    100
#define SETTLE_FAST_TRIES 50
#define SETTLE_SLOW_MS    1000

struct sensor_state sensor_states[CONFIG_REMAPPR_SENSOR_MAX];
K_MUTEX_DEFINE(sensor_lock);

/* The active config's entries (none = every setting on its default). */
static struct remappr_sensor_entry active[CONFIG_REMAPPR_SENSOR_ENTRIES_MAX];
static uint16_t active_count;

static struct k_work_delayable settle_work;
static uint16_t settle_tries;
static bool started;

uint8_t remappr_sensor_count(void)
{
	const size_t n = (size_t)(_remappr_sensor_list_end - _remappr_sensor_list_start);

	return (uint8_t)MIN(n, (size_t)CONFIG_REMAPPR_SENSOR_MAX);
}

const struct remappr_sensor *remappr_sensor_at(uint8_t index)
{
	return (index < remappr_sensor_count()) ? &_remappr_sensor_list_start[index] : NULL;
}

int remappr_sensor_find(uint8_t cls, uint8_t id)
{
	for (uint8_t i = 0; i < remappr_sensor_count(); i++) {
		const struct remappr_sensor_desc *d = _remappr_sensor_list_start[i].desc;

		if (d->cls == cls && remappr_sensor_setting_find(d, id) != NULL) {
			return i;
		}
	}
	return -ENOENT;
}

static bool is_personality(const struct remappr_sensor_setting *s)
{
	return (s->flags & REMAPPR_SENSOR_FLAG_PERSONALITY) != 0U;
}

/* Set @p s on @p sensor: snapped, and skipped when it already holds it. */
static int put(const struct remappr_sensor *sensor, const struct remappr_sensor_setting *s,
	       int32_t value, int32_t *applied)
{
	int32_t now = 0;
	const int32_t want = remappr_sensor_value_snap(s, value);

	if (sensor->api->get(sensor->dev, s->id, &now) == 0 && now == want) {
		*applied = now;
		return 0;
	}
	return sensor->api->set(sensor->dev, s->id, want, applied);
}

/* Read every setting's value as its default. */
static int capture_defaults(uint8_t i)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const struct remappr_sensor_desc *d = sensor->desc;

	for (uint8_t pos = 0; pos < d->setting_count; pos++) {
		if (is_personality(&d->settings[pos])) {
			continue;
		}

		const int err = sensor->api->get(sensor->dev, d->settings[pos].id,
						 &sensor_states[i].dflt[pos]);

		if (err != 0) {
			return err;
		}
	}
	return 0;
}

/* The board's remappr,setting-defaults over the hardware's values. A pair the
 * adapter does not list, or out of range, is a board-build mistake: logged. */
static void apply_board_defaults(uint8_t i)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);

	for (uint8_t k = 0; k + 1U < sensor->default_count; k += 2U) {
		const uint8_t id = (uint8_t)sensor->defaults[k];
		const int32_t value = sensor->defaults[k + 1U];
		const int pos = remappr_sensor_setting_index(sensor->desc, id);
		const struct remappr_sensor_setting *s =
			(pos < 0) ? NULL : &sensor->desc->settings[pos];

		if (s == NULL || is_personality(s) || remappr_sensor_value_check(s, value) != 0) {
			LOG_WRN("%s: board default 0x%02x = %d refused", sensor->desc->name, id,
				value);
			continue;
		}
		if (put(sensor, s, value, &sensor_states[i].dflt[pos]) != 0) {
			LOG_WRN("%s: board default 0x%02x not set", sensor->desc->name, id);
		}
	}
}

/* The active config's value for setting @p s of sensor @p i, else its default;
 * a gated option without its procedure's result is the default too. */
static int32_t wanted(uint8_t i, uint8_t pos)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const struct remappr_sensor_setting *s = &sensor->desc->settings[pos];
	int32_t value = sensor_states[i].dflt[pos];

	for (uint16_t k = 0; k < active_count; k++) {
		if (active[k].sensor == i && active[k].id == s->id) {
			value = active[k].value;
		}
	}
	if (remappr_sensor_value_gated(s, value) &&
	    (sensor->api->has_result == NULL ||
	     !sensor->api->has_result(sensor->dev, s->procedure))) {
		LOG_WRN("%s: 0x%02x = %d needs a procedure first; default kept",
			sensor->desc->name, s->id, value);
		return sensor_states[i].dflt[pos];
	}
	return value;
}

/* Every setting of sensor @p i to what the active config says. Lock held. */
static void apply_active(uint8_t i)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const struct remappr_sensor_desc *d = sensor->desc;

	sensor_states[i].live = 0U;
	for (uint8_t pos = 0; pos < d->setting_count; pos++) {
		int32_t applied = 0;

		if (is_personality(&d->settings[pos])) {
			continue;
		}
		if (put(sensor, &d->settings[pos], wanted(i, pos), &applied) != 0) {
			LOG_WRN("%s: 0x%02x not applied", d->name, d->settings[pos].id);
		}
	}
}

int sensor_settle(uint8_t i)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	struct sensor_state *st = &sensor_states[i];

	if (st->settled) {
		return 0;
	}
	if (!sensor->api->ready(sensor->dev) || capture_defaults(i) != 0) {
		return -EAGAIN;
	}
	apply_board_defaults(i);
	st->settled = true;
	apply_active(i);
	LOG_INF("%s: settled (%u settings)", sensor->desc->name, sensor->desc->setting_count);
	return 0;
}

void sensor_drop_ungated(uint8_t i)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const struct remappr_sensor_desc *d = sensor->desc;

	for (uint8_t pos = 0; pos < d->setting_count; pos++) {
		const struct remappr_sensor_setting *s = &d->settings[pos];
		int32_t now = 0;
		int32_t applied = 0;

		if (sensor->api->get(sensor->dev, s->id, &now) != 0 ||
		    !remappr_sensor_value_gated(s, now) ||
		    (sensor->api->has_result != NULL &&
		     sensor->api->has_result(sensor->dev, s->procedure))) {
			continue;
		}
		(void)put(sensor, s, sensor_states[i].dflt[pos], &applied);
		sensor_states[i].live &= ~(1U << pos);
	}
}

static void settle_handler(struct k_work *work)
{
	bool waiting = false;

	ARG_UNUSED(work);
	k_mutex_lock(&sensor_lock, K_FOREVER);
	for (uint8_t i = 0; i < remappr_sensor_count(); i++) {
		waiting |= (sensor_settle(i) != 0);
	}
	k_mutex_unlock(&sensor_lock);
	if (!waiting) {
		return;
	}
	settle_tries++;
	k_work_reschedule(&settle_work, K_MSEC((settle_tries < SETTLE_FAST_TRIES)
						       ? SETTLE_FAST_MS
						       : SETTLE_SLOW_MS));
}

int remappr_sensor_start(void)
{
	if (started) {
		return 0;
	}
	started = true;
	if (_remappr_sensor_list_end - _remappr_sensor_list_start > CONFIG_REMAPPR_SENSOR_MAX) {
		LOG_WRN("more sensors than CONFIG_REMAPPR_SENSOR_MAX; the rest are unused");
	}
	sensor_store_load();
	k_work_init_delayable(&settle_work, settle_handler);
	k_work_reschedule(&settle_work, K_NO_WAIT);
	return 0;
}

int remappr_sensor_set(uint8_t index, uint8_t id, int32_t value, int32_t *applied)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(index);
	const struct remappr_sensor_setting *s =
		(sensor == NULL) ? NULL : remappr_sensor_setting_find(sensor->desc, id);

	if (s == NULL) {
		return -ENOENT;
	}
	if (remappr_sensor_value_check(s, remappr_sensor_value_snap(s, value)) != 0) {
		return -EINVAL;
	}
	k_mutex_lock(&sensor_lock, K_FOREVER);

	const int err = put(sensor, s, value, applied);

	k_mutex_unlock(&sensor_lock);
	return err;
}

/* The descriptors of the sensors present, in index order. */
static uint8_t descs(const struct remappr_sensor_desc **out)
{
	const uint8_t n = remappr_sensor_count();

	for (uint8_t i = 0; i < n; i++) {
		out[i] = _remappr_sensor_list_start[i].desc;
	}
	return n;
}

int remappr_sensor_config_check(const uint8_t *blob, size_t len)
{
	static struct remappr_sensor_entry scratch[CONFIG_REMAPPR_SENSOR_ENTRIES_MAX];
	const struct remappr_sensor_desc *list[CONFIG_REMAPPR_SENSOR_MAX];
	uint16_t n = 0;

	k_mutex_lock(&sensor_lock, K_FOREVER);

	int rc = remappr_config_decode_sensor(blob, len, scratch, ARRAY_SIZE(scratch), &n);

	if (rc == REMAPPR_CONFIG_OK) {
		rc = remappr_sensor_entries_check(scratch, n, list, descs(list));
	}
	k_mutex_unlock(&sensor_lock);
	return rc;
}

int remappr_sensor_config_apply(const uint8_t *blob, size_t len)
{
	uint16_t n = 0;
	int rc = REMAPPR_CONFIG_OK;

	k_mutex_lock(&sensor_lock, K_FOREVER);
	if (blob != NULL) {
		rc = remappr_config_decode_sensor(blob, len, active, ARRAY_SIZE(active), &n);
	}
	active_count = (rc == REMAPPR_CONFIG_OK) ? n : 0U;
	for (uint8_t i = 0; i < remappr_sensor_count(); i++) {
		sensor_states[i].live = 0U;
		if (sensor_states[i].settled) {
			apply_active(i);
		}
	}
	k_mutex_unlock(&sensor_lock);
	return rc;
}

#if defined(CONFIG_REMAPPR_MODULE_MGR)
/* On the unified boot path the module manager starts the subsystem; an image
 * without it (the mouse) starts it from its device-config service. The
 * adapters are what bring the subsystem into an image, so it needs no
 * capability of its own. */
REMAPPR_MODULE_DEFINE(remappr_sensor_module, .name = "sensor", .start = remappr_sensor_start);
#endif
