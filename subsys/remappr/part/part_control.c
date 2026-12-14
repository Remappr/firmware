// Pattern check: Strategy (Tier 1) — extended — fills the remappr_control_sensor_ops table control_sensor.c dispatches through, as joystick_config.c fills the joystick ops.
/*
 * Remappr part subsystem — the PART-namespace ops (docs/protocols/part-wire-v1.md): read
 * a setting with its default, set one live until the next COMMIT, run a
 * procedure and store its result (its status says when one is stored), read
 * what a result suggests and the metrics, each on one channel of the part.
 * Every op settles the part first if it can; one that is not up yet answers
 * -EAGAIN (ERR_STATE).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/kernel.h>

#include <remappr/control.h>
#include <remappr/control_contributor.h>
#include <remappr/part_registry.h>

#include "part_internal.h"

/* Is @p ch a channel part @p part has? */
static bool channel_ok(const struct remappr_part *part, uint8_t ch)
{
	return ch < MIN(remappr_part_channels(part->desc), (uint8_t)CONFIG_REMAPPR_PART_CHANNELS_MAX);
}

/* Part @p i settled, with setting @p id at *@p pos; lock held on success. */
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

static int op_get(void *user, uint8_t i, uint8_t ch, uint8_t id, int32_t *value,
		  int32_t *dflt)
{
	const struct remappr_part *part = remappr_part_at(i);
	int pos = 0;

	ARG_UNUSED(user);
	if (part == NULL || !channel_ok(part, ch)) {
		return -EINVAL;
	}

	int err = hold(i, id, &pos);

	if (err != 0) {
		return err;
	}

	const struct remappr_part_setting *s = &part->desc->settings[pos];
	const uint8_t c = remappr_part_per_channel(s) ? ch : 0U;

	err = part->api->get(part->dev, c, id, value);
	/* A personality setting has no default of its own: it is what it is. */
	*dflt = (s->flags & REMAPPR_PART_FLAG_PERSONALITY) ? *value : part_state(i)->dflt[c][pos];
	k_mutex_unlock(&part_lock);
	return err;
}

/* Does @p part hold a result of procedure @p proc on channel @p ch? */
static bool stored(const struct remappr_part *part, uint8_t ch, uint8_t proc)
{
	return part->api->has_result != NULL && part->api->has_result(part->dev, ch, proc);
}

/* May @p value go on setting @p s of @p part, channel @p ch, live? */
static int live_ok(const struct remappr_part *part, uint8_t ch,
		   const struct remappr_part_setting *s, int32_t value)
{
	if (ch != 0U && !remappr_part_per_channel(s)) {
		return -EINVAL;
	}
	if (s->flags & REMAPPR_PART_FLAG_PERSONALITY) {
		return -EPERM;
	}
	if (remappr_part_value_check(s, value) != 0) {
		return -EINVAL;
	}
	if (remappr_part_value_gated(s, value) && !stored(part, ch, s->procedure)) {
		return -EPERM;
	}
	return 0;
}

static int op_set(void *user, uint8_t i, uint8_t ch, uint8_t id, int32_t value,
		  int32_t *applied)
{
	const struct remappr_part *part = remappr_part_at(i);
	int pos = 0;

	ARG_UNUSED(user);
	if (part == NULL || !channel_ok(part, ch)) {
		return -EINVAL;
	}

	int err = hold(i, id, &pos);

	if (err != 0) {
		return err;
	}

	const struct remappr_part_setting *s = &part->desc->settings[pos];

	err = live_ok(part, ch, s, value);
	if (err == 0) {
		err = part->api->set(part->dev, ch, id, remappr_part_value_snap(s, value),
				     applied);
	}
	if (err == 0) {
		part_state(i)->live[ch] |= BIT(pos);
	}
	k_mutex_unlock(&part_lock);
	return err;
}

/* The channels a run on @p ch covers: one, or every one for CH_ALL. A
 * procedure that is not PER_CHANNEL runs on channel 0 (asked as 0 or CH_ALL).
 * @return false for a channel the part does not have. */
static bool proc_channels(const struct remappr_part *part,
			  const struct remappr_part_procedure *p, uint8_t *ch,
			  uint8_t *first, uint8_t *last)
{
	const uint8_t n = MIN(remappr_part_channels(part->desc),
			      (uint8_t)CONFIG_REMAPPR_PART_CHANNELS_MAX);

	if (!(p->flags & REMAPPR_PART_PROC_PER_CHANNEL)) {
		if (*ch != 0U && *ch != REMAPPR_PART_CH_ALL) {
			return false;
		}
		*ch = 0U;
	}
	if (*ch == REMAPPR_PART_CH_ALL) {
		*first = 0U;
		*last = n - 1U;
		return true;
	}
	*first = *ch;
	*last = *ch;
	return *ch < n;
}

/* Part @p i's procedure @p proc: its position, and the channels @p ch covers;
 * lock held on success. */
static int hold_proc(uint8_t i, uint8_t proc, uint8_t *ch, int *pos, uint8_t *first,
		     uint8_t *last)
{
	const struct remappr_part *part = remappr_part_at(i);
	const struct remappr_part_procedure *p =
		(part == NULL) ? NULL : remappr_part_procedure_find(part->desc, proc);

	if (p == NULL || part->api->run == NULL || part->api->status == NULL) {
		return -ENOENT;
	}
	if (!proc_channels(part, p, ch, first, last)) {
		return -EINVAL;
	}
	*pos = (int)(p - part->desc->procedures);
	k_mutex_lock(&part_lock, K_FOREVER);
	if (part_settle(i) != 0) {
		k_mutex_unlock(&part_lock);
		return -EAGAIN;
	}
	return 0;
}

/* A run that finished with a result: store it once per channel. Lock held. */
static void keep_result(uint8_t i, uint8_t proc, int pos, uint8_t first, uint8_t last,
			const struct remappr_part_status *st)
{
	const struct remappr_part *part = remappr_part_at(i);
	const uint8_t bit = (uint8_t)BIT(pos);

	if (st->state != REMAPPR_PART_STATE_DONE) {
		return;
	}
	for (uint8_t c = first; c <= last; c++) {
		if (!(part_state(i)->store_due[c] & bit)) {
			continue;
		}
		part_state(i)->store_due[c] &= (uint8_t)~bit;
		if (part->desc->procedures[pos].flags & REMAPPR_PART_PROC_HAS_RESULT) {
			part_store_save(i, c, proc);
		}
	}
}

/* The status flags the adapter leaves 0: is a result stored now (on the first
 * channel asked)? One restored at boot reads IDLE with HAS_RESULT set. */
static void status_flags(uint8_t i, uint8_t ch, uint8_t proc, struct remappr_part_status *st)
{
	st->flags = stored(remappr_part_at(i), ch, proc) ? REMAPPR_PART_STATUS_HAS_RESULT : 0U;
}

/* What a step leaves to the subsystem on channels @p first..@p last: a run to
 * store once DONE, or a stored result gone (or changed back). Lock held. */
static void after_step(uint8_t i, uint8_t proc, int pos, uint8_t step, uint8_t first,
		       uint8_t last)
{
	for (uint8_t c = first; c <= last; c++) {
		if (step == REMAPPR_PART_STEP_BEGIN) {
			part_state(i)->store_due[c] |= (uint8_t)BIT(pos);
		} else if (step == REMAPPR_PART_STEP_RESET) {
			part_store_forget(i, c, proc);
		} else if (step == REMAPPR_PART_STEP_UNDO) {
			part_store_save(i, c, proc);
		}
	}
	if (step == REMAPPR_PART_STEP_RESET || step == REMAPPR_PART_STEP_UNDO) {
		part_drop_ungated(i);
	}
}

static int op_run(void *user, uint8_t i, uint8_t ch, uint8_t proc, uint8_t step,
		  struct remappr_part_status *st)
{
	uint8_t first = 0U;
	uint8_t last = 0U;
	int pos = 0;
	int err = hold_proc(i, proc, &ch, &pos, &first, &last);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_part *part = remappr_part_at(i);

	err = part->api->run(part->dev, ch, proc, step, st);
	if (err == 0) {
		after_step(i, proc, pos, step, first, last);
		keep_result(i, proc, pos, first, last, st);
		status_flags(i, first, proc, st);
	}
	k_mutex_unlock(&part_lock);
	return err;
}

static int op_status(void *user, uint8_t i, uint8_t ch, uint8_t proc,
		     struct remappr_part_status *st)
{
	uint8_t first = 0U;
	uint8_t last = 0U;
	int pos = 0;
	int err = hold_proc(i, proc, &ch, &pos, &first, &last);

	ARG_UNUSED(user);
	if (err != 0) {
		return err;
	}

	const struct remappr_part *part = remappr_part_at(i);

	err = part->api->status(part->dev, ch, proc, st);
	if (err == 0) {
		keep_result(i, proc, pos, first, last, st);
		status_flags(i, first, proc, st);
	}
	k_mutex_unlock(&part_lock);
	return err;
}

static int op_metrics(void *user, uint8_t i, uint8_t ch, int32_t *values)
{
	const struct remappr_part *part = remappr_part_at(i);

	ARG_UNUSED(user);
	if (part == NULL || part->api->metrics == NULL) {
		return -ENOENT;
	}
	if (!channel_ok(part, ch)) {
		return -EINVAL;
	}
	k_mutex_lock(&part_lock, K_FOREVER);

	const int err = part->api->metrics(part->dev, ch, values);

	k_mutex_unlock(&part_lock);
	return err;
}

static int op_suggest(void *user, uint8_t i, uint8_t ch, uint8_t proc,
		      struct remappr_part_suggestion *out, uint8_t max)
{
	const struct remappr_part *part = remappr_part_at(i);

	ARG_UNUSED(user);
	if (part == NULL || remappr_part_procedure_find(part->desc, proc) == NULL) {
		return -ENOENT;
	}
	if (!channel_ok(part, ch)) {
		return -EINVAL;
	}
	if (part->api->suggest == NULL) {
		return 0; /* the part measures nothing to suggest */
	}
	k_mutex_lock(&part_lock, K_FOREVER);

	const int n = part->api->suggest(part->dev, ch, proc, out, max);

	k_mutex_unlock(&part_lock);
	return n;
}

static const struct remappr_control_sensor_ops sensor_ops = {
	.count = op_count,
	.desc = op_desc,
	.get = op_get,
	.set = op_set,
	.run = op_run,
	.status = op_status,
	.metrics = op_metrics,
	.suggest = op_suggest,
};

void remappr_part_control_wire(struct remappr_control *c)
{
	if (remappr_part_count() == 0U) {
		return;
	}
	remappr_control_set_sensor_ops(c, &sensor_ops, NULL);
}

/* Every image with parts serves the SENSOR namespace (a trackball, a matrix,
 * a battery, ...), through whichever control core it has. */
REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(remappr_part, remappr_part_control_wire);

int remappr_part_live_set(uint8_t index, uint8_t ch, uint8_t id, int32_t value,
			  int32_t *applied)
{
	return op_set(NULL, index, ch, id, value, applied);
}

int remappr_part_run(uint8_t index, uint8_t ch, uint8_t proc, uint8_t step,
		     struct remappr_part_status *st)
{
	return op_run(NULL, index, ch, proc, step, st);
}

int remappr_part_suggest(uint8_t index, uint8_t ch, uint8_t proc,
			 struct remappr_part_suggestion *out, uint8_t max)
{
	return op_suggest(NULL, index, ch, proc, out, max);
}
