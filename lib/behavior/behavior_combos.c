/*
 * Remappr behavior engine — combos (split out of behavior.c for navigability;
 * see behavior_internal.h). Pure C; all engine state lives in the caller-owned
 * struct remappr_engine. Functions crossing the core boundary use the eng_
 * prefix and are declared in behavior_internal.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

#include <string.h>

/* ---- combos --------------------------------------------------------------- */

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
	for (uint8_t i = 0; i < e->km->num_combos; i++) {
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
	for (uint8_t i = 0; i < e->km->num_combos; i++) {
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

static void combo_output_press(struct remappr_engine *e, int idx)
{
	const struct remappr_behavior *o = &e->km->combos[idx].output;
	struct remappr_combo_state *cs = &e->combo[idx];

	cs->active = true;
	cs->out_usage = 0U;
	cs->out_mods = 0U;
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
		eng_layer_push(e, (uint8_t)o->hold);
		cs->pushed_layer = (int16_t)o->hold;
		break;
	default:
		break;
	}
	eng_emit(e);
}

static void combo_output_release(struct remappr_engine *e, int idx)
{
	struct remappr_combo_state *cs = &e->combo[idx];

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
	for (uint8_t i = 0; i < e->km->num_combos; i++) {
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
			if (e->combo_cap_count < REMAPPR_BEHAVIOR_COMBO_KEYS) {
				e->combo_cap[e->combo_cap_count++] = *ev;
			}
			int idx = find_complete_combo(e);

			if (idx >= 0) {
				combo_output_press(e, idx);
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
			for (uint8_t i = 0; i < e->km->num_combos; i++) {
				const struct remappr_combo *c = &e->km->combos[i];

				if (!e->combo[i].active &&
				    combo_matches_layer(e, c) &&
				    eng_position_in_list(c->positions,
						     c->num_positions,
						     ev->position)) {
					uint32_t dl = ev->time_us +
						      MS_US(c->timeout_ms);

					if (e->combo_cap_count == 1U ||
					    dl < e->combo_deadline_us) {
						e->combo_deadline_us = dl;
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

