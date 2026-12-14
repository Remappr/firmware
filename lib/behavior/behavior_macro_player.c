/*
 * Remappr behavior engine — the macro player (§43.5) (split out of behavior.c for navigability;
 * see behavior_internal.h). Keymap macros, dynamic-macro slots, Unicode
 * sequences and autocorrect corrections all play through it, so it is built
 * with any of them (CONFIG_REMAPPR_BEHAVIOR_MACRO_PLAYER). Pure C; all engine state lives in the caller-owned
 * struct remappr_engine. Functions crossing the core boundary use the eng_
 * prefix and are declared in behavior_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

#include <string.h>

/* ---- macros (§43.5) -------------------------------------------------------
 *
 * A macro plays an ordered step list to completion: PRESS/RELEASE hold or drop
 * a usage, TAP does both, WAIT pauses until a later tick. At most one macro runs
 * at a time (a second invocation while one is active is ignored). The player
 * owns every key/mod it presses so a config swap (or a malformed unbalanced
 * macro) can never strand output — macro_release_all drops the remainder.
 *
 * Press and release are SEPARATE eng_emit()s, so the host sees discrete keystrokes
 * (a tap = a keydown report then a keyup report).
 */

static void macro_press_usage(struct remappr_engine *e, uint8_t usage)
{
	struct remappr_macro_player *m = &e->mac;

	if (usage == 0U) {
		return;
	}
	if (REMAPPR_USAGE_IS_MOD(usage)) {
		uint8_t bit = REMAPPR_USAGE_MOD_BIT(usage);

		e->held_mods |= bit;
		m->held_mods = (uint8_t)(m->held_mods | bit);
	} else {
		/* Refuse a press the pool cannot track: an untracked key would
		 * survive macro_release_all and stay down after the macro ends. */
		if (m->held_key_count >= REMAPPR_BEHAVIOR_MACRO_HELD) {
			return;
		}
		remappr_kbd_set_key(&e->out, usage, true);
		m->held_keys[m->held_key_count++] = usage;
	}
	eng_emit(e);
}

static void macro_release_usage(struct remappr_engine *e, uint8_t usage)
{
	struct remappr_macro_player *m = &e->mac;

	if (usage == 0U) {
		return;
	}
	if (REMAPPR_USAGE_IS_MOD(usage)) {
		uint8_t bit = REMAPPR_USAGE_MOD_BIT(usage);

		e->held_mods = (uint8_t)(e->held_mods & ~bit);
		m->held_mods = (uint8_t)(m->held_mods & ~bit);
	} else {
		remappr_kbd_set_key(&e->out, usage, false);
		for (uint8_t i = 0; i < m->held_key_count; i++) {
			if (m->held_keys[i] == usage) {
				m->held_keys[i] =
					m->held_keys[--m->held_key_count];
				break;
			}
		}
	}
	eng_emit(e);
}

/* Drop anything the macro still holds (end-of-macro safety / config flush). */
void eng_macro_release_all(struct remappr_engine *e)
{
	struct remappr_macro_player *m = &e->mac;
	bool changed = false;

	while (m->held_key_count > 0U) {
		remappr_kbd_set_key(&e->out,
				    m->held_keys[--m->held_key_count], false);
		changed = true;
	}
	if (m->held_mods != 0U) {
		e->held_mods = (uint8_t)(e->held_mods & ~m->held_mods);
		m->held_mods = 0U;
		changed = true;
	}
	if (changed) {
		eng_emit(e);
	}
}

#if REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0
/* A CALL step plays keymap macro @p index inline, then the caller goes on. One
 * past the last macro or past the depth limit is skipped. */
static void macro_call(struct remappr_engine *e, uint16_t index)
{
	struct remappr_macro_player *m = &e->mac;

	if (e->km == NULL || e->km->macros == NULL || index >= e->km->num_macros ||
	    m->call_depth >= REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH) {
		return;
	}
	m->calls[m->call_depth++] = (struct remappr_macro_frame){
		.macro = m->macro, .step_idx = m->step_idx};
	m->macro = &e->km->macros[index];
	m->step_idx = 0U;
}

/* The current macro ended: resume its caller. False at the outermost macro. */
static bool macro_return(struct remappr_macro_player *m)
{
	if (m->call_depth == 0U) {
		return false;
	}
	m->call_depth--;
	m->macro = m->calls[m->call_depth].macro;
	m->step_idx = m->calls[m->call_depth].step_idx;
	return true;
}

/* A step follows, in this macro or a caller's: the inter-step gap applies. */
static bool macro_more_steps(const struct remappr_macro_player *m)
{
	if (m->step_idx < m->macro->num_steps) {
		return true;
	}
	for (uint8_t i = 0; i < m->call_depth; i++) {
		if (m->calls[i].step_idx < m->calls[i].macro->num_steps) {
			return true;
		}
	}
	return false;
}
#else
static inline bool macro_return(struct remappr_macro_player *m)
{
	(void)m;
	return false;
}

static inline bool macro_more_steps(const struct remappr_macro_player *m)
{
	return m->step_idx < m->macro->num_steps;
}
#endif

/* Run steps until a WAIT (or a default inter-step / tap-hold gap) pauses
 * playback or the macro ends. keymap->macro_default_wait_ms inserts a gap
 * between steps and macro_default_tap_ms holds each TAP for that long before
 * releasing; both default to 0 (instant, today's behavior) and an explicit
 * WAIT step always overrides the inter-step default. */
void eng_macro_pump(struct remappr_engine *e)
{
	struct remappr_macro_player *m = &e->mac;
	uint16_t tap_ms = (e->km != NULL) ? e->km->macro_default_tap_ms : 0U;
	uint16_t wait_ms = (e->km != NULL) ? e->km->macro_default_wait_ms : 0U;

	while (m->active) {
		if (m->waiting) {
			if (!eng_due(e->now_us, m->resume_us)) {
				return;
			}
			m->waiting = false;

			/* A deferred TAP release completes here (default tap
			 * duration); then the inter-step gap applies. */
			if (m->pending_tap_usage != 0U) {
				macro_release_usage(e, m->pending_tap_usage);
				m->pending_tap_usage = 0U;
				if (wait_ms != 0U && macro_more_steps(m)) {
					m->waiting = true;
					m->resume_us =
						e->now_us + MS_US(wait_ms);
					return;
				}
				continue;
			}
		}
		if (m->pause_release) {
			return; /* resumed by eng_macro_pos_released() */
		}
		if (m->step_idx >= m->macro->num_steps) {
			if (macro_return(m)) {
				continue; /* a called macro ended: its caller goes on */
			}
			eng_macro_release_all(e);
			m->active = false;
			m->macro = NULL;
			m->pending_tap_usage = 0U;
			return;
		}

		const struct remappr_macro_step *s =
			&m->macro->steps[m->step_idx++];
		bool inter_step_gap = true;

		switch (s->op) {
		case REMAPPR_MACRO_TAP:
			macro_press_usage(e, (uint8_t)s->arg);
			if (tap_ms != 0U && (uint8_t)s->arg != 0U) {
				/* Hold the tap; release on resume, where the
				 * inter-step gap then applies. */
				m->pending_tap_usage = (uint8_t)s->arg;
				m->waiting = true;
				m->resume_us = e->now_us + MS_US(tap_ms);
				return;
			}
			macro_release_usage(e, (uint8_t)s->arg);
			break;
		case REMAPPR_MACRO_PRESS:
			macro_press_usage(e, (uint8_t)s->arg);
			break;
		case REMAPPR_MACRO_RELEASE:
			macro_release_usage(e, (uint8_t)s->arg);
			break;
		case REMAPPR_MACRO_WAIT:
			m->waiting = true;
			m->resume_us = e->now_us + MS_US(s->arg);
			return; /* explicit wait overrides the default gap */
		case REMAPPR_MACRO_PAUSE_FOR_RELEASE:
			/* Hold playback until the invoking key lifts.
			 * Already lifted — or a
			 * replay with no invoking position — runs through. */
			if (m->invoker_down) {
				m->pause_release = true;
				return;
			}
			inter_step_gap = false;
			break;
#if REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0
		case REMAPPR_MACRO_CALL:
			/* The called steps play as if inline: no gap of its own. */
			macro_call(e, s->arg);
			inter_step_gap = false;
			break;
#endif
		default:
			inter_step_gap = false;
			break;
		}

		/* Default inter-step gap: pause between steps (never after the
		 * last), unless the step already returned with its own timing. */
		if (inter_step_gap && wait_ms != 0U && macro_more_steps(m)) {
			m->waiting = true;
			m->resume_us = e->now_us + MS_US(wait_ms);
			return;
		}
	}
}

/* Play an arbitrary macro not in keymap->macros (dynamic record/replay, §5.2-D). */
void eng_start_macro_direct(struct remappr_engine *e, uint16_t pos,
			       const struct remappr_macro *m)
{
	struct remappr_macro_player *p = &e->mac;

	if (p->active || m == NULL || m->num_steps == 0U) {
		return;
	}
	p->active = true;
	p->waiting = false;
	p->pause_release = false;
	p->invoker_down = true;
	p->invoke_pos = pos;
	p->macro = m;
	p->step_idx = 0U;
	p->held_mods = 0U;
	p->held_key_count = 0U;
	p->pending_tap_usage = 0U;
#if REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0
	p->call_depth = 0U;
#endif
	eng_macro_pump(e);
}

/* The invoking key lifted: run through a PAUSE_FOR_RELEASE, or just note the
 * release so a later pause step falls through. */
void eng_macro_pos_released(struct remappr_engine *e, uint16_t pos)
{
	struct remappr_macro_player *m = &e->mac;

	if (!m->active || m->invoke_pos != pos) {
		return;
	}
	m->invoker_down = false;
	if (m->pause_release) {
		m->pause_release = false;
		eng_macro_pump(e);
	}
}

/* Resume a WAIT-paused macro when its delay is due. Returns true if it ran. */
bool eng_macro_tick(struct remappr_engine *e, uint32_t now)
{
	if (e->mac.active && e->mac.waiting && eng_due(now, e->mac.resume_us)) {
		e->now_us = now;
		eng_macro_pump(e);
		return true;
	}
	return false;
}

