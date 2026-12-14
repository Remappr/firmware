/*
 * Remappr device power levels: time since the last activity -> level.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/power.h>

#include <errno.h>
#include <stddef.h>

#include <zephyr/sys/util.h>

#include <dt-bindings/remappr/sensor.h>

static const struct remappr_power_timeouts defaults = {
	.idle_ms = REMAPPR_POWER_IDLE_MS_DEFAULT,
	.sleep_ms = REMAPPR_POWER_SLEEP_MS_DEFAULT,
	.off_ms = REMAPPR_POWER_OFF_MS_DEFAULT,
};

/* The timeout of @p level (IDLE..OFF); 0 = never. */
static uint32_t timeout_of(const struct remappr_power *p, enum remappr_power_level level)
{
	const uint32_t by_level[] = {
		[REMAPPR_POWER_IDLE] = p->t.idle_ms,
		[REMAPPR_POWER_SLEEP] = p->t.sleep_ms,
		[REMAPPR_POWER_OFF] = p->t.off_ms,
	};

	return (level == REMAPPR_POWER_ACTIVE) ? 0U : by_level[level];
}

/* The deepest level whose timeout has passed after @p idle ms. */
static enum remappr_power_level level_for(const struct remappr_power *p, uint32_t idle)
{
	enum remappr_power_level lvl = REMAPPR_POWER_ACTIVE;

	for (int l = REMAPPR_POWER_IDLE; l <= REMAPPR_POWER_OFF; l++) {
		uint32_t t = timeout_of(p, (enum remappr_power_level)l);

		if (t != 0U && idle >= t) {
			lvl = (enum remappr_power_level)l;
		}
	}
	return lvl;
}

void remappr_power_init(struct remappr_power *p, const struct remappr_power_timeouts *t,
			uint32_t now_ms)
{
	p->t = (t != NULL) ? *t : defaults;
	p->level = REMAPPR_POWER_ACTIVE;
	p->last_activity_ms = now_ms;
	p->external = false;
	p->held = false;
	p->cap = REMAPPR_POWER_OFF;
	p->leader = REMAPPR_POWER_NO_LEADER;
	p->grace_ms = 0U;
}

void remappr_power_set_timeouts(struct remappr_power *p, const struct remappr_power_timeouts *t)
{
	p->t = (t != NULL) ? *t : defaults;
}

enum remappr_power_level remappr_power_activity(struct remappr_power *p, uint32_t now_ms)
{
	p->last_activity_ms = now_ms;
	p->level = REMAPPR_POWER_ACTIVE;
	return p->level;
}

enum remappr_power_level remappr_power_set_external(struct remappr_power *p, bool present,
						    uint32_t now_ms)
{
	p->external = present;
	if (present) {
		return remappr_power_activity(p, now_ms);
	}
	p->last_activity_ms = now_ms; /* unplugged: the idle clock starts now */
	return p->level;
}

void remappr_power_set_held(struct remappr_power *p, bool held)
{
	p->held = held;
}

void remappr_power_set_leader(struct remappr_power *p, uint8_t level, uint32_t grace_ms,
			      uint32_t now_ms)
{
	if (level != REMAPPR_POWER_NO_LEADER && level > REMAPPR_POWER_OFF) {
		return; /* not a level: keep what we follow */
	}
	if (p->leader != REMAPPR_POWER_NO_LEADER && level == REMAPPR_POWER_NO_LEADER) {
		(void)remappr_power_activity(p, now_ms); /* own clock from now */
	}
	p->leader = level;
	p->grace_ms = grace_ms;
}

void remappr_power_set_cap(struct remappr_power *p, enum remappr_power_level cap)
{
	p->cap = cap;
}

/* The deepest level the clock may reach now: IDLE while an input is held, and
 * never past the cap. */
static enum remappr_power_level deepest(const struct remappr_power *p)
{
	const enum remappr_power_level d = p->held ? REMAPPR_POWER_IDLE : REMAPPR_POWER_OFF;

	return MIN(d, p->cap);
}

/* Following a leader: its level, ACTIVE within the grace of own activity. */
static enum remappr_power_level follow(struct remappr_power *p, uint32_t now_ms)
{
	const bool recent = (now_ms - p->last_activity_ms) < p->grace_ms;
	const enum remappr_power_level lvl =
		recent ? REMAPPR_POWER_ACTIVE : (enum remappr_power_level)p->leader;

	p->level = MIN(lvl, deepest(p));
	return p->level;
}

enum remappr_power_level remappr_power_tick(struct remappr_power *p, uint32_t now_ms)
{
	if (p->leader != REMAPPR_POWER_NO_LEADER) {
		return follow(p, now_ms);
	}
	if (p->external) {
		p->level = REMAPPR_POWER_ACTIVE;
		return p->level;
	}

	enum remappr_power_level due = level_for(p, now_ms - p->last_activity_ms);

	if (due > deepest(p)) {
		due = deepest(p);
	}
	if (due > p->level) {
		p->level = due;
	}
	return p->level;
}

uint32_t remappr_power_next_ms(const struct remappr_power *p, uint32_t now_ms)
{
	if (p->leader != REMAPPR_POWER_NO_LEADER) {
		const uint32_t since = now_ms - p->last_activity_ms;

		/* The grace ending is the only change of our own; the leader's
		 * level arrives through remappr_power_set_leader. */
		return (since < p->grace_ms && p->leader != REMAPPR_POWER_ACTIVE)
			       ? p->grace_ms - since
			       : UINT32_MAX;
	}
	if (p->external) {
		return UINT32_MAX;
	}

	const uint32_t idle = now_ms - p->last_activity_ms;
	uint32_t next = UINT32_MAX;

	for (int l = p->level + 1; l <= (int)deepest(p); l++) {
		uint32_t t = timeout_of(p, (enum remappr_power_level)l);

		if (t == 0U) {
			continue;
		}
		uint32_t left = (idle >= t) ? 0U : t - idle;

		if (left < next) {
			next = left;
		}
	}
	return next;
}

uint8_t remappr_power_output_pct(enum remappr_power_level level, uint8_t sleep_mode,
				 uint8_t dim_pct)
{
	if (level == REMAPPR_POWER_ACTIVE || level == REMAPPR_POWER_IDLE) {
		return REMAPPR_POWER_OUTPUT_FULL;
	}
	if (level != REMAPPR_POWER_SLEEP) {
		return 0U;
	}
	if (sleep_mode == REMAPPR_SENSOR_SLEEP_ON) {
		return REMAPPR_POWER_OUTPUT_FULL;
	}
	if (sleep_mode == REMAPPR_SENSOR_SLEEP_DIM) {
		return (dim_pct > REMAPPR_POWER_OUTPUT_FULL) ? REMAPPR_POWER_OUTPUT_FULL : dim_pct;
	}
	return 0U;
}

void remappr_power_output_init(struct remappr_power_output *o)
{
	o->mode = REMAPPR_SENSOR_SLEEP_OFF;
	o->dim_pct = REMAPPR_POWER_OUTPUT_DIM_DEFAULT;
}

int remappr_power_output_get(const struct remappr_power_output *o, uint8_t id, int32_t *value)
{
	if (id == REMAPPR_SENSOR_SLEEP_MODE) {
		*value = o->mode;
		return 0;
	}
	if (id == REMAPPR_SENSOR_SLEEP_DIM_PCT) {
		*value = o->dim_pct;
		return 0;
	}
	return -EINVAL;
}

int remappr_power_output_set(struct remappr_power_output *o, uint8_t id, int32_t value)
{
	if (id == REMAPPR_SENSOR_SLEEP_MODE && value >= REMAPPR_SENSOR_SLEEP_OFF &&
	    value <= REMAPPR_SENSOR_SLEEP_ON) {
		o->mode = (uint8_t)value;
		return 0;
	}
	if (id == REMAPPR_SENSOR_SLEEP_DIM_PCT && value >= 1 &&
	    value <= (int32_t)REMAPPR_POWER_OUTPUT_FULL) {
		o->dim_pct = (uint8_t)value;
		return 0;
	}
	return -EINVAL;
}
