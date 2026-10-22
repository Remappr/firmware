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
#include <remappr/part_registry.h>

#include "part_internal.h"

/* Sensor @p i settled, with setting @p id at *@p pos; lock held on success. */
static int hold(uint8_t i, uint8_t id, int *pos)
{
	const struct remappr_part *part = remappr_part_at(i);

	if (part == NULL) {
		return -ENOENT;
	}
	*pos = remappr_part_setting_index(part->desc, id);
	if (*pos < 0) {
		return -ENOENT;
	}
	k_mutex_lock(&part_lock, K_FOREVER);
	if (part_settle(i) != 0) {
		k_mutex_unlock(&part_lock);
		return -EAGAIN;
	}
	return 0;
}

static uint8_t op_count(void *user)
{
	ARG_UNUSED(user);
	return remappr_part_count();
}

static const struct remappr_part_desc *op_desc(void *user, uint8_t i)
{
	const struct remappr_part *part = remappr_part_at(i);

	ARG_UNUSED(user);
	return (part == NULL) ? NULL : part->desc;
}

static int op_get(void *user, uint8_t i, uint8_t id, int32_t *value, int32_t *dflt)
{
	int pos = 0;
	int err = hold(i, id, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_part *part = remappr_part_at(i);
	const bool personality =
		(part->desc->settings[pos].flags & REMAPPR_PART_FLAG_PERSONALITY) != 0U;

	err = part->api->get(part->dev, id, value);
	/* A personality setting has no default of its own: it is what it is. */
	*dflt = personality ? *value : part_states[i].dflt[pos];
	k_mutex_unlock(&part_lock);
	return err;
}

/* Does @p sensor hold a result of procedure @p proc? */
static bool stored(const struct remappr_part *part, uint8_t proc)
{
	return part->api->has_result != NULL && part->api->has_result(part->dev, proc);
}

/* May @p value go on setting @p s of @p sensor live? */
static int live_ok(const struct remappr_part *part, const struct remappr_part_setting *s,
		   int32_t value)
{
	if (s->flags & REMAPPR_PART_FLAG_PERSONALITY) {
		return -EPERM;
	}
	if (remappr_part_value_check(s, value) != 0) {
		return -EINVAL;
	}
	if (remappr_part_value_gated(s, value) && !stored(part, s->procedure)) {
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

	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_setting *s = &part->desc->settings[pos];

	err = live_ok(part, s, value);
	if (err == 0) {
		err = part->api->set(part->dev, id, remappr_part_value_snap(s, value),
				       applied);
	}
	if (err == 0) {
		part_states[i].live |= 1U << pos;
	}
	k_mutex_unlock(&part_lock);
	return err;
}

/* Sensor @p i's procedure @p proc and its position; lock held on success. */
static int hold_proc(uint8_t i, uint8_t proc, int *pos)
{
	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_procedure *p =
		(part == NULL) ? NULL : remappr_part_procedure_find(part->desc, proc);

	if (p == NULL || part->api->run == NULL || part->api->status == NULL) {
		return -ENOENT;
	}
	*pos = (int)(p - part->desc->procedures);
	k_mutex_lock(&part_lock, K_FOREVER);
	if (part_settle(i) != 0) {
		k_mutex_unlock(&part_lock);
		return -EAGAIN;
	}
	return 0;
}

/* A run that finished with a result: store it once. Lock held. */
static void keep_result(uint8_t i, uint8_t proc, int pos,
			const struct remappr_part_status *st)
{
	const struct remappr_part *part = remappr_part_at(i);
	const uint8_t bit = (uint8_t)(1U << pos);

	if (st->state != REMAPPR_PART_STATE_DONE || !(part_states[i].store_due & bit)) {
		return;
	}
	part_states[i].store_due &= (uint8_t)~bit;
	if (part->desc->procedures[pos].flags & REMAPPR_PART_PROC_HAS_RESULT) {
		part_store_save(i, proc);
	}
}

/* The status flags the adapter leaves 0: is a result stored now? One restored
 * at boot reads IDLE with HAS_RESULT set. */
static void status_flags(uint8_t i, uint8_t proc, struct remappr_part_status *st)
{
	st->flags = stored(remappr_part_at(i), proc) ? REMAPPR_PART_STATUS_HAS_RESULT : 0U;
}

static int op_run(void *user, uint8_t i, uint8_t proc, uint8_t step,
		  struct remappr_part_status *st)
{
	int pos = 0;
	int err = hold_proc(i, proc, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_part *part = remappr_part_at(i);

	err = part->api->run(part->dev, proc, step, st);
	if (err == 0 && step == REMAPPR_PART_STEP_BEGIN) {
		part_states[i].store_due |= (uint8_t)(1U << pos);
	}
	if (err == 0 && step == REMAPPR_PART_STEP_RESET) {
		part_store_forget(i, proc);
		part_drop_ungated(i);
	}
	if (err == 0) {
		keep_result(i, proc, pos, st);
		status_flags(i, proc, st);
	}
	k_mutex_unlock(&part_lock);
	return err;
}

static int op_status(void *user, uint8_t i, uint8_t proc, struct remappr_part_status *st)
{
	int pos = 0;
	int err = hold_proc(i, proc, &pos);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_part *part = remappr_part_at(i);

	err = part->api->status(part->dev, proc, st);
	if (err == 0) {
		keep_result(i, proc, pos, st);
		status_flags(i, proc, st);
	}
	k_mutex_unlock(&part_lock);
	return err;
}

static int op_metrics(void *user, uint8_t i, int32_t *values)
{
	const struct remappr_part *part = remappr_part_at(i);

	ARG_UNUSED(user);
	if (part == NULL || part->api->metrics == NULL) {
		return -ENOENT;
	}
	k_mutex_lock(&part_lock, K_FOREVER);

	const int err = part->api->metrics(part->dev, values);

	k_mutex_unlock(&part_lock);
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

void remappr_part_control_wire(struct remappr_control *c)
{
	if (remappr_part_count() == 0U) {
		return;
	}
	remappr_control_set_sensor_ops(c, &sensor_ops, NULL);
}
