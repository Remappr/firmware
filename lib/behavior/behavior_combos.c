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

static bool key_in_any_candidate_combo(struct remappr_engine *e, uint16_t pos)
{
	for (uint8_t i = 0; i < combo_count(e); i++) {
		const struct remappr_combo *c = &e->km->combos[i];

		if (!e->combo[i].active && combo_matches_layer(e, c) &&
		    eng_position_in_list(c->positions, c->num_positions, pos)) {
			return true;
		}
	}
	return false;
}

/* A combo is complete when every one of its positions is in the capture set. */
static int find_complete_combo(struct remappr_engine *e)
{
	for (uint8_t i = 0; i < combo_count(e); i++) {
		const struct remappr_combo *c = &e->km->combos[i];

		if (e->combo[i].active || !combo_matches_layer(e, c)) {
			continue;
		}
		bool all = c->num_positions > 0U;

		for (uint8_t k = 0; k < c->num_positions; k++) {
			bool found = false;

			for (uint8_t j = 0; j < e->combo_cap_count; j++) {
				if (e->combo_cap[j].position == c->positions[k] &&
				    e->combo_cap[j].pressed) {
					found = true;
					break;
				}
			}
			if (!found) {
				all = false;
				break;
			}
		}
		if (all) {
			return (int)i;
		}
	}
	return -1;
}

/* Any other combo output runs through the shared invocation primitive, owned by
 * the combo's first member position — idle while the combo holds it, since the
 * members' presses were consumed by the combo — so it gets the full behavior
 * pipeline (mods, macros, media keys, toggles, ...) and is retracted through
 * that position when the combo releases. */
static void combo_dispatch(struct remappr_engine *e, int idx,
			   const struct remappr_key_event *ev)
{
	const struct remappr_combo *c = &e->km->combos[idx];
	struct remappr_combo_state *cs = &e->combo[idx];
	struct remappr_behavior bh = c->output; /* copy: apply may re-enter */
	uint16_t owner = c->positions[0];
	struct remappr_key_event oev = {
		.position = owner,
		.pressed = true,
		.time_us = ev->time_us,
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

static void combo_output_press(struct remappr_engine *e, int idx,
			       const struct remappr_key_event *ev)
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
		combo_dispatch(e, idx, ev);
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
		if (e->combo[i].active &&
		    eng_position_in_list(e->km->combos[i].positions,
				     e->km->combos[i].num_positions, pos)) {
			return (int)i;
		}
	}
	return -1;
}

/* Replay every captured combo candidate as an ordinary event (combo failed or
 * timed out). The flushing guard stops combos_try from re-capturing them. */
void eng_combo_flush_all(struct remappr_engine *e)
{
	struct remappr_key_event batch[REMAPPR_BEHAVIOR_COMBO_KEYS];
	uint8_t n = e->combo_cap_count;

	e->combo_cap_count = 0U;
	e->combo_capturing = false;
	if (n == 0U) {
		return;
	}
	memcpy(batch, e->combo_cap, sizeof(batch[0]) * n);

	e->combo_flushing = true;
	for (uint8_t i = 0; i < n; i++) {
		eng_process_event(e, &batch[i]);
	}
	e->combo_flushing = false;
}

/* Replay captured candidates that are NOT members of the just-fired combo. */
static void combo_flush_nonmembers(struct remappr_engine *e, int idx)
{
	const struct remappr_combo *c = &e->km->combos[idx];
	struct remappr_key_event batch[REMAPPR_BEHAVIOR_COMBO_KEYS];
	uint8_t n = 0U;

	for (uint8_t i = 0; i < e->combo_cap_count; i++) {
		if (!eng_position_in_list(c->positions, c->num_positions,
				      e->combo_cap[i].position)) {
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

/*
 * Combos front stage. Returns true if it consumed `ev`. Presses that touch a
 * candidate combo are captured until the combo completes (fire), a non-combo
 * key arrives, a captured key releases, or the window expires (flush as normal).
 */
bool eng_combos_try(struct remappr_engine *e,
		       const struct remappr_key_event *ev)
{
	if (e->combo_flushing || e->km->num_combos == 0U) {
		return false;
	}

	if (ev->pressed) {
		if (e->combo_capturing) {
			if (e->combo_cap_count >= REMAPPR_BEHAVIOR_COMBO_KEYS) {
				/* Capture pool full without a combo forming: give
				 * up on it (flush the candidates as ordinary keys)
				 * and run this press afresh — it may start a new
				 * capture — instead of silently dropping it. */
				e->stats.combo_overflows++;
				eng_combo_flush_all(e);
				eng_process_event(e, ev);
				return true;
			}
			e->combo_cap[e->combo_cap_count++] = *ev;

			int idx = find_complete_combo(e);

			if (idx >= 0) {
				combo_output_press(e, idx, ev);
				combo_flush_nonmembers(e, idx);
				return true;
			}
			if (!key_in_any_candidate_combo(e, ev->position)) {
				eng_combo_flush_all(e); /* includes this event */
				return true;
			}
			return true;
		}
		if (key_in_any_candidate_combo(e, ev->position)) {
			e->combo_capturing = true;
			e->combo_cap_count = 0U;
			e->combo_cap[e->combo_cap_count++] = *ev;
			e->combo_deadline_us = ev->time_us;
			/* Window = shortest candidate timeout touching this key. */
			bool first = true;

			for (uint8_t i = 0; i < combo_count(e); i++) {
				const struct remappr_combo *c = &e->km->combos[i];

				if (!e->combo[i].active &&
				    combo_matches_layer(e, c) &&
				    eng_position_in_list(c->positions,
						     c->num_positions,
						     ev->position)) {
					uint32_t dl = ev->time_us +
						      MS_US(c->timeout_ms);

					if (first ||
					    eng_before(dl, e->combo_deadline_us)) {
						e->combo_deadline_us = dl;
						first = false;
					}
				}
			}
			return true;
		}
		return false;
	}

	/* release */
	int idx = active_combo_with_member(e, ev->position);

	if (idx >= 0) {
		combo_output_release(e, idx);
		return true; /* the combo output is gone; key wasn't a key */
	}
	if (e->combo_capturing) {
		/* A captured key released before the combo formed: it fails. */
		eng_combo_flush_all(e);
		return false; /* let this release process normally */
	}
	return false;
}

