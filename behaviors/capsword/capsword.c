/*
 * &capsword: shift letters until the word ends.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void capsword_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	(void)bh;
	/* Toggle the modal auto-shift; emits nothing itself. */
	e->caps_word_active = !e->caps_word_active;
	e->caps_word_timed = e->caps_word_active && e->km != NULL &&
			     e->km->caps_word_idle_ms != 0U;
	if (e->caps_word_timed) {
		e->caps_word_deadline_us =
			e->now_us + MS_US(e->km->caps_word_idle_ms);
	}
}

/* Idle timeout: auto-exit once idle past the deadline (unarmed = never). */
static inline bool capsword_tick(struct remappr_engine *e, uint32_t now)
{
	if (!e->caps_word_active || !e->caps_word_timed ||
	    !eng_due(now, e->caps_word_deadline_us)) {
		return false;
	}
	e->caps_word_active = false;
	e->caps_word_timed = false;
	return true;
}

static inline bool capsword_deadline(const struct remappr_engine *e, uint32_t *due)
{
	*due = e->caps_word_deadline_us;
	return e->caps_word_active && e->caps_word_timed;
}
