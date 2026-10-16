// Pattern check: Strategy (Tier 1) — extended — fills the remappr_control_sensor_ops table control_sensor.c dispatches through, as joystick_config.c fills the joystick ops.
/*
 * Remappr sensor subsystem — the SENSOR-namespace ops (sensor-settings plan
 * §3): read a setting with its default, set one live until the next COMMIT,
 * run a procedure and store its result (its status says when one is stored),
 * read the metrics. Every op settles the sensor first if it can; one that is
 * not up yet answers -EAGAIN (ERR_STATE).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/kernel.h>

#include <remappr/control.h>
#include <remappr/sensor_registry.h>

#include "sensor_internal.h"

/* Sensor @p i settled, with setting @p id at *@p pos; lock held on success. */
static int hold(uint8_t i, uint8_t id, int *pos)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);

	if (sensor == NULL) {
		return -ENOENT;
	}
	*pos = remappr_sensor_setting_index(sensor->desc, id);
	if (*pos < 0) {
		return -ENOENT;
	}
	k_mutex_lock(&sensor_lock, K_FOREVER);
	if (sensor_settle(i) != 0) {
		k_mutex_unlock(&sensor_lock);
		return -EAGAIN;
	}
	return 0;
}

static uint8_t op_count(void *user)
{
	ARG_UNUSED(user);
	return remappr_sensor_count();
}

static const struct remappr_sensor_desc *op_desc(void *user, uint8_t i)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);

	ARG_UNUSED(user);
	return (sensor == NULL) ? NULL : sensor->desc;
}

static int op_get(void *user, uint8_t i, uint8_t id, int32_t *value, int32_t *dflt)
{
	int pos = 0;
	int err = hold(i, id, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const bool personality =
		(sensor->desc->settings[pos].flags & REMAPPR_SENSOR_FLAG_PERSONALITY) != 0U;

	err = sensor->api->get(sensor->dev, id, value);
	/* A personality setting has no default of its own: it is what it is. */
	*dflt = personality ? *value : sensor_states[i].dflt[pos];
	k_mutex_unlock(&sensor_lock);
	return err;
}

/* Does @p sensor hold a result of procedure @p proc? */
static bool stored(const struct remappr_sensor *sensor, uint8_t proc)
{
	return sensor->api->has_result != NULL && sensor->api->has_result(sensor->dev, proc);
}

/* May @p value go on setting @p s of @p sensor live? */
static int live_ok(const struct remappr_sensor *sensor, const struct remappr_sensor_setting *s,
		   int32_t value)
{
	if (s->flags & REMAPPR_SENSOR_FLAG_PERSONALITY) {
		return -EPERM;
	}
	if (remappr_sensor_value_check(s, value) != 0) {
		return -EINVAL;
	}
	if (remappr_sensor_value_gated(s, value) && !stored(sensor, s->procedure)) {
		return -EPERM;
	}
	return 0;
}

static int op_set(void *user, uint8_t i, uint8_t id, int32_t value, int32_t *applied)
{
	int pos = 0;
	int err = hold(i, id, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const struct remappr_sensor_setting *s = &sensor->desc->settings[pos];

	err = live_ok(sensor, s, value);
	if (err == 0) {
		err = sensor->api->set(sensor->dev, id, remappr_sensor_value_snap(s, value),
				       applied);
	}
	if (err == 0) {
		sensor_states[i].live |= 1U << pos;
	}
	k_mutex_unlock(&sensor_lock);
	return err;
}

/* Sensor @p i's procedure @p proc and its position; lock held on success. */
static int hold_proc(uint8_t i, uint8_t proc, int *pos)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const struct remappr_sensor_procedure *p =
		(sensor == NULL) ? NULL : remappr_sensor_procedure_find(sensor->desc, proc);

	if (p == NULL || sensor->api->run == NULL || sensor->api->status == NULL) {
		return -ENOENT;
	}
	*pos = (int)(p - sensor->desc->procedures);
	k_mutex_lock(&sensor_lock, K_FOREVER);
	if (sensor_settle(i) != 0) {
		k_mutex_unlock(&sensor_lock);
		return -EAGAIN;
	}
	return 0;
}

/* A run that finished with a result: store it once. Lock held. */
static void keep_result(uint8_t i, uint8_t proc, int pos,
			const struct remappr_sensor_status *st)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);
	const uint8_t bit = (uint8_t)(1U << pos);

	if (st->state != REMAPPR_SENSOR_STATE_DONE || !(sensor_states[i].store_due & bit)) {
		return;
	}
	sensor_states[i].store_due &= (uint8_t)~bit;
	if (sensor->desc->procedures[pos].flags & REMAPPR_SENSOR_PROC_HAS_RESULT) {
		sensor_store_save(i, proc);
	}
}

/* The status flags the adapter leaves 0: is a result stored now? One restored
 * at boot reads IDLE with HAS_RESULT set. */
static void status_flags(uint8_t i, uint8_t proc, struct remappr_sensor_status *st)
{
	st->flags = stored(remappr_sensor_at(i), proc) ? REMAPPR_SENSOR_STATUS_HAS_RESULT : 0U;
}

static int op_run(void *user, uint8_t i, uint8_t proc, uint8_t step,
		  struct remappr_sensor_status *st)
{
	int pos = 0;
	int err = hold_proc(i, proc, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_sensor *sensor = remappr_sensor_at(i);

	err = sensor->api->run(sensor->dev, proc, step, st);
	if (err == 0 && step == REMAPPR_SENSOR_STEP_BEGIN) {
		sensor_states[i].store_due |= (uint8_t)(1U << pos);
	}
	if (err == 0 && step == REMAPPR_SENSOR_STEP_RESET) {
		sensor_store_forget(i, proc);
		sensor_drop_ungated(i);
	}
	if (err == 0) {
		keep_result(i, proc, pos, st);
		status_flags(i, proc, st);
	}
	k_mutex_unlock(&sensor_lock);
	return err;
}

static int op_status(void *user, uint8_t i, uint8_t proc, struct remappr_sensor_status *st)
{
	int pos = 0;
	int err = hold_proc(i, proc, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_sensor *sensor = remappr_sensor_at(i);

	err = sensor->api->status(sensor->dev, proc, st);
	if (err == 0) {
		keep_result(i, proc, pos, st);
		status_flags(i, proc, st);
	}
	k_mutex_unlock(&sensor_lock);
	return err;
}

static int op_metrics(void *user, uint8_t i, int32_t *values)
{
	const struct remappr_sensor *sensor = remappr_sensor_at(i);

	ARG_UNUSED(user);
	if (sensor == NULL || sensor->api->metrics == NULL) {
		return -ENOENT;
	}
	k_mutex_lock(&sensor_lock, K_FOREVER);

	const int err = sensor->api->metrics(sensor->dev, values);

	k_mutex_unlock(&sensor_lock);
	return err;
}

static const struct remappr_control_sensor_ops sensor_ops = {
	.count = op_count,
	.desc = op_desc,
	.get = op_get,
	.set = op_set,
	.run = op_run,
	.status = op_status,
	.metrics = op_metrics,
};

void remappr_sensor_control_wire(struct remappr_control *c)
{
	if (remappr_sensor_count() == 0U) {
		return;
	}
	remappr_control_set_sensor_ops(c, &sensor_ops, NULL);
}
