/*
 * Remappr behavior engine — combos (split out of behavior.c for navigability;
 * see behavior_internal.h). Built with the combos family
 * (CONFIG_REMAPPR_BEHAVIOR_COMBOS). Pure C; all engine state lives in the caller-owned
 * struct remappr_engine. Functions crossing the core boundary use the eng_
 * prefix and are declared in behavior_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

#include <string.h>

/* ---- combos --------------------------------------------------------------- */

/* Combos the engine can track: the keymap's count is a config u8, but the
 * per-combo state array is only REMAPPR_BEHAVIOR_COMBO_MAX long. */
static uint8_t combo_count(const struct remappr_engine *e)
{
	return (e->km->num_combos < REMAPPR_BEHAVIOR_COMBO_MAX)
		       ? e->km->num_combos
		       : (uint8_t)REMAPPR_BEHAVIOR_COMBO_MAX;
}

static bool combo_matches_layer(struct remappr_engine *e,
				const struct remappr_combo *c)
{
	uint8_t active = e->layer_depth > 0U
			       ? e->layer_stack[e->layer_depth - 1]
			       : e->base_layer;

	return c->layer == REMAPPR_COMBO_ANY_LAYER || c->layer == active;
}

static bool combo_has(const struct remappr_engine *e, int i, uint16_t pos)
{
	const struct remappr_combo *c = &e->km->combos[i];

	return eng_position_in_list(c->positions, c->num_positions, pos);
}

/* Combo @p i can form now. */
static bool combo_open(struct remappr_engine *e, uint8_t i)
{
	return !e->combo[i].active && combo_matches_layer(e, &e->km->combos[i]);
}

/* The shortest formation window (ms) of the open combos @p pos is in; -1 = in none. */
static int32_t combo_window_ms(struct remappr_engine *e, uint16_t pos)
{
	int32_t best = -1;

	for (uint8_t i = 0; i < combo_count(e); i++) {
		const struct remappr_combo *c = &e->km->combos[i];

		if (combo_open(e, i) && combo_has(e, i, pos) &&
		    (best < 0 || c->timeout_ms < best)) {
			best = c->timeout_ms;
		}
	}
	return best;
}

static bool combo_captured(const struct remappr_engine *e, uint16_t pos)
{
	for (uint8_t j = 0; j < e->combo_cap_count; j++) {
		if (e->combo_cap[j].position == pos) {
			return true;
		}
	}
	return false;
}

/* The open combo with every position captured: the longest one, the first in the
 * keymap among equals; -1 = none. *longer = one that is not complete has every
 * captured key and fits the capture pool, so a longer one can still form. */
static int find_complete_combo(struct remappr_engine *e, bool *longer)
{
	int best = -1;

	*longer = false;
	for (uint8_t i = 0; i < combo_count(e); i++) {
		const struct remappr_combo *c = &e->km->combos[i];
		uint8_t n = 0U;

		if (!combo_open(e, i)) {
			continue;
		}
		while (n < c->num_positions && combo_captured(e, c->positions[n])) {
			n++;
		}
		if (n == c->num_positions) {
			if (n > (best < 0 ? 0U : e->km->combos[best].num_positions)) {
				best = (int)i;
			}
		} else if (c->num_positions <= REMAPPR_BEHAVIOR_COMBO_KEYS) {
			uint8_t j = 0U;

			while (j < e->combo_cap_count &&
			       combo_has(e, i, e->combo_cap[j].position)) {
				j++;
			}
			*longer = *longer || j == e->combo_cap_count;
		}
	}
	return best;
}

/* Any other combo output runs through the shared invocation primitive, owned by
 * the combo's first member position — idle while the combo holds it, since the
 * members' presses were consumed by the combo — so it gets the full behavior
 * pipeline (mods, macros, media keys, toggles, ...) and is retracted through
 * that position when the combo releases. */
static void combo_dispatch(struct remappr_engine *e, int idx)
{
	const struct remappr_combo *c = &e->km->combos[idx];
	struct remappr_combo_state *cs = &e->combo[idx];
	struct remappr_behavior bh = c->output; /* copy: apply may re-enter */
	uint16_t owner = c->positions[0];
	struct remappr_key_event oev = {
		.position = owner,
		.pressed = true,
		.time_us = e->now_us,
	};

	if (owner >= e->pos_cap) {
		return;
	}
	cs->dispatched = true;
	eng_apply_behavior(e, owner, &bh, &oev, e->last_input_us, e->have_input);

	/* A combo is decided the moment it forms, so an output that would wait
	 * on a further decision settles now: a tap-hold as its tap (held until
	 * the combo releases), a tap-dance as its first tap. A leader keeps
	 * capturing and swallows the members' releases, so the combo has nothing
	 * left to hold. */
	if (eng_pending_at(e, owner)) {
		eng_resolve_as_tap(e, false);
	}
	if (eng_tapdance_at(e, owner)) {
		eng_resolve_tapdance(e);
	}
	if (eng_leader_at(e, owner)) {
		cs->active = false;
		cs->dispatched = false;
	}
}

static void combo_output_press(struct remappr_engine *e, int idx)
{
	const struct remappr_behavior *o = &e->km->combos[idx].output;
	struct remappr_combo_state *cs = &e->combo[idx];

	cs->active = true;
	cs->out_usage = 0U;
	cs->out_mods = 0U;
	cs->dispatched = false;
	cs->pushed_layer = -1;

	switch (o->type) {
	case REMAPPR_BH_KEY:
		if (REMAPPR_USAGE_IS_MOD(o->tap)) {
			uint8_t bit = REMAPPR_USAGE_MOD_BIT(o->tap);

			e->held_mods |= bit;
			cs->out_mods = bit;
		} else {
			remappr_kbd_set_key(&e->out, (uint8_t)o->tap, true);
			cs->out_usage = (uint8_t)o->tap;
		}
		break;
	case REMAPPR_BH_MOMENTARY:
		if (eng_layer_valid(e, o->hold)) {
			eng_layer_push(e, (uint8_t)o->hold);
			cs->pushed_layer = (int16_t)o->hold;
		}
		break;
	default:
		combo_dispatch(e, idx);
		return; /* the invocation emitted whatever it changed */
	}
	eng_emit(e);
}

static void combo_output_release(struct remappr_engine *e, int idx)
{
	struct remappr_combo_state *cs = &e->combo[idx];

	if (cs->dispatched) {
		uint16_t owner = e->km->combos[idx].positions[0];

		eng_release_pos_output(e, owner);
		eng_macro_pos_released(e, owner);
		cs->dispatched = false;
	}
	if (cs->out_usage != 0U) {
		remappr_kbd_set_key(&e->out, cs->out_usage, false);
	}
	if (cs->out_mods != 0U) {
		e->held_mods = (uint8_t)(e->held_mods & ~cs->out_mods);
	}
	if (cs->pushed_layer >= 0) {
		eng_layer_pop(e, (uint8_t)cs->pushed_layer);
	}
	cs->active = false;
	cs->out_usage = 0U;
	cs->out_mods = 0U;
	cs->pushed_layer = -1;
	eng_emit(e);
}

static int active_combo_with_member(struct remappr_engine *e, uint16_t pos)
{
	for (uint8_t i = 0; i < combo_count(e); i++) {
		if (e->combo[i].active && combo_has(e, i, pos)) {
			return (int)i;
		}
	}
	return -1;
}

/* Replay the captured candidates as ordinary events, but for the members of the
 * combo @p idx that just fired (-1 = none did). The flushing guard stops
 * eng_combos_try from capturing them again. */
static void combo_replay(struct remappr_engine *e, int idx)
{
	struct remappr_key_event batch[REMAPPR_BEHAVIOR_COMBO_KEYS];
	uint8_t n = 0U;

	for (uint8_t i = 0; i < e->combo_cap_count; i++) {
		if (idx < 0 || !combo_has(e, idx, e->combo_cap[i].position)) {
			batch[n++] = e->combo_cap[i];
		}
	}
	e->combo_cap_count = 0U;
	e->combo_capturing = false;

	e->combo_flushing = true;
	for (uint8_t i = 0; i < n; i++) {
		eng_process_event(e, &batch[i]);
	}
	e->combo_flushing = false;
}

/* The capture ends: a complete combo that waited for a longer one fires, and the
 * other candidates are ordinary keys. */
void eng_combo_flush_all(struct remappr_engine *e)
{
	bool longer;
	const int idx = find_complete_combo(e, &longer);

	if (idx >= 0) {
		combo_output_press(e, idx);
	}
	combo_replay(e, idx);
}

/*
 * Combos front stage. Returns true if it consumed `ev`. Presses that touch a
 * candidate combo are captured until the combo completes (fire), a non-combo
 * key arrives, a captured key releases, or the window expires (flush as normal).
 * A complete combo waits while a longer one can still form, and fires when the
 * capture ends in any of these ways.
 */
bool eng_combos_try(struct remappr_engine *e,
		       const struct remappr_key_event *ev)
{
	if (e->combo_flushing || e->km->num_combos == 0U) {
		return false;
	}

	if (ev->pressed) {
		if (e->combo_capturing) {
			/* Pool full without a combo forming: give up on it and run
			 * this press afresh (it may start a new capture) instead of
			 * silently dropping it. */
			bool afresh = e->combo_cap_count >= REMAPPR_BEHAVIOR_COMBO_KEYS;

			if (afresh) {
				e->stats.combo_overflows++;
			} else {
				bool longer;

				e->combo_cap[e->combo_cap_count++] = *ev;

				const int idx = find_complete_combo(e, &longer);

				if (idx >= 0 && !longer) {
					/* One that waited for a longer combo goes
					 * without this key, which may start its own. */
					afresh = !combo_has(e, idx, ev->position);
					if (afresh) {
						e->combo_cap_count--;
					}
				} else if (combo_window_ms(e, ev->position) >= 0) {
					return true; /* still forming */
				}
			}
			eng_combo_flush_all(e);
			if (afresh) {
				eng_process_event(e, ev);
			}
			return true;
		}

		const int32_t window = combo_window_ms(e, ev->position);

		if (window < 0) {
			return false;
		}
		e->combo_capturing = true;
		e->combo_cap_count = 0U;
		e->combo_cap[e->combo_cap_count++] = *ev;
		e->combo_deadline_us = ev->time_us + MS_US(window);
		return true;
	}

	/* release */
	int idx = active_combo_with_member(e, ev->position);

	if (idx < 0 && e->combo_capturing) {
		/* A captured key released before the combo formed: it fails. One
		 * that waited for a longer combo fires, and this may be its key. */
		eng_combo_flush_all(e);
		idx = active_combo_with_member(e, ev->position);
		if (idx < 0) {
			/* The replayed press may have opened a decision (a
			 * tap-hold): its release belongs to that. */
			eng_process_event(e, ev);
			return true;
		}
	}
	if (idx >= 0) {
		combo_output_release(e, idx);
		return true; /* the combo output is gone; key wasn't a key */
	}
	return false; /* let this release process normally */
}

