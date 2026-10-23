/*
 * Remappr device power levels: time since the last activity -> level.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/power.h>

#include <stddef.h>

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

enum remappr_power_level remappr_power_tick(struct remappr_power *p, uint32_t now_ms)
{
	if (p->external) {
		p->level = REMAPPR_POWER_ACTIVE;
		return p->level;
	}

	enum remappr_power_level due = level_for(p, now_ms - p->last_activity_ms);

	if (due > p->level) {
		p->level = due;
	}
	return p->level;
}

uint32_t remappr_power_next_ms(const struct remappr_power *p, uint32_t now_ms)
{
	if (p->external) {
		return UINT32_MAX;
	}

	const uint32_t idle = now_ms - p->last_activity_ms;
	uint32_t next = UINT32_MAX;

	for (int l = p->level + 1; l <= REMAPPR_POWER_OFF; l++) {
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
