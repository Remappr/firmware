/*
 * Remappr behavior engine — tap-hold resolution + captured-event replay (split out of behavior.c for navigability;
 * see behavior_internal.h). Pure C; all engine state lives in the caller-owned
 * struct remappr_engine. Functions crossing the core boundary use the eng_
 * prefix and are declared in behavior_internal.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

#include <string.h>

/* ---- tap-hold ------------------------------------------------------------- */

static uint32_t tapping_term_us(struct remappr_engine *e,
				const struct remappr_behavior *bh)
{
	uint16_t ms = bh->tapping_term_ms;

	if (ms == 0U) {
		/* &tunetapterm runtime override wins over the keymap default. */
		ms = e->tap_term_override_ms != 0U ? e->tap_term_override_ms
						   : e->km->default_tapping_term_ms;
	}
	return MS_US(ms);
}

/* Consume any armed one-shot layer now that a key has produced output. */
void eng_consume_sticky_layer(struct remappr_engine *e)
{
	e->sticky_layer = -1;
}

static void apply_hold_output(struct remappr_engine *e,
			      const struct remappr_pending *p)
{
	struct remappr_pos_state *ps = &e->pos[p->position];

	if (p->bh.type == REMAPPR_BH_MOD_TAP) {
		uint8_t mods = (uint8_t)p->bh.hold;

		e->held_mods |= mods;
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
		ps->has_output = true;
		eng_emit(e);
	} else if (p->bh.type == REMAPPR_BH_LAYER_TAP ||
		   p->bh.type == REMAPPR_BH_LAYER_TAP_TOGGLE) {
		eng_push_owned_layer(e, p->position, p->bh.hold);
	} else if (p->bh.type == REMAPPR_BH_AUTO_SHIFT) {
		/* Held past the term: emit the shifted form (mods+usage) as a
		 * momentary key. Both the mods and the usage are owned by this
		 * position, so its physical release retracts them together. Set
		 * the mods first so eng_output_usage()'s emit shows mods+key in one
		 * report (no unshifted-key frame). */
		uint8_t mods = (uint8_t)p->bh.hold;

		e->held_mods |= mods;
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
		ps->has_output = true;
		eng_output_usage(e, p->position, (uint8_t)p->bh.tap);
	}
}

static void undo_hold_output(struct remappr_engine *e,
			     const struct remappr_pending *p)
{
	struct remappr_pos_state *ps = &e->pos[p->position];

	if (p->bh.type == REMAPPR_BH_MOD_TAP) {
		uint8_t mods = (uint8_t)p->bh.hold;

		e->held_mods = (uint8_t)(e->held_mods & ~mods);
		ps->out_mods = (uint8_t)(ps->out_mods & ~mods);
		eng_emit(e);
	} else if (p->bh.type == REMAPPR_BH_LAYER_TAP ||
		   p->bh.type == REMAPPR_BH_LAYER_TAP_TOGGLE) {
		/* Pop only what the eager hold actually pushed (an out-of-range
		 * layer was never pushed, and its low byte may alias another). */
		if (ps->pushed_layer >= 0) {
			eng_layer_pop(e, (uint8_t)ps->pushed_layer);
			ps->pushed_layer = -1;
		}
	} else if (p->bh.type == REMAPPR_BH_AUTO_SHIFT) {
		/* Eager hold (hold_while_undecided) converted to a tap: retract
		 * the shifted key + mods before resolve_as_tap emits the plain
		 * usage. */
		uint8_t mods = (uint8_t)p->bh.hold;

		if (ps->out_usage != 0U) {
			remappr_kbd_set_key(&e->out, ps->out_usage, false);
			ps->out_usage = 0U;
		}
		e->held_mods = (uint8_t)(e->held_mods & ~mods);
		ps->out_mods = (uint8_t)(ps->out_mods & ~mods);
		eng_emit(e);
	}
}

static void replay_captured(struct remappr_engine *e);

void eng_resolve_as_hold(struct remappr_engine *e)
{
	struct remappr_pending p = e->pending; /* copy: replay may re-enter */
	struct remappr_pos_state *ps = &e->pos[p.position];

	e->pending.active = false;

	if (!p.hold_sent) {
		apply_hold_output(e, &p);
	}

	/* retro_tap eligibility: held alone, no interrupting key. Salvaged to a
	 * tap on release iff still nothing intervened (press_seq unchanged). */
	if ((p.bh.flags & REMAPPR_BHF_RETRO_TAP) != 0U && !p.interrupted) {
		ps->retro_pending = true;
		ps->retro_usage = (uint8_t)p.bh.tap;
		ps->retro_seq = e->press_seq;
	}

	replay_captured(e);
}

void eng_resolve_as_tap(struct remappr_engine *e, bool from_release)
{
	struct remappr_pending p = e->pending;

	e->pending.active = false;

	if (p.hold_sent) {
		undo_hold_output(e, &p);
	}

	eng_consume_sticky_layer(e);

	if (p.bh.type == REMAPPR_BH_LAYER_TAP_TOGGLE) {
		/* Tap of a tap-toggle: flip the layer on/off (persists), no key. */
		eng_toggle_layer(e, p.bh.hold);
		if (from_release) {
			e->pos[p.position].down = false;
			e->pos[p.position].last_release_us = e->now_us;
		}
		replay_captured(e);
		return;
	}

	if (from_release) {
		/* Key already physically up: emit a complete tap. */
		eng_output_usage(e, p.position, (uint16_t)p.bh.tap);
		eng_release_pos_output(e, p.position);
		e->pos[p.position].down = false;
		e->pos[p.position].last_release_us = e->now_us;
	} else {
		/* Still held: press now, release on the physical release. */
		eng_output_usage(e, p.position, (uint16_t)p.bh.tap);
	}

	replay_captured(e);
}

/* Force the pending decision (if any) to a tap — used on pool exhaustion and
 * queue overflow so a dropped event can never strand a tap-hold wait (§24). */
void eng_force_resolve(struct remappr_engine *e)
{
	if (e->pending.active) {
		e->stats.forced_resolves++;
		eng_resolve_as_tap(e, false);
	}
	if (e->td.active) {
		e->stats.forced_resolves++;
		eng_resolve_tapdance(e);
	}
	if (e->leader.active) {
		eng_leader_cancel(e);
	}
}

void eng_start_pending(struct remappr_engine *e, uint16_t pos,
			  const struct remappr_behavior *bh, uint32_t now)
{
	e->pending.active = true;
	e->pending.position = pos;
	e->pending.bh = *bh;
	e->pending.deadline_us = now + tapping_term_us(e, bh);
	e->pending.hold_sent = false;
	e->pending.interrupted = false;
	e->pending.interrupt_pos = 0U;

	if ((bh->flags & REMAPPR_BHF_HOLD_WHILE_UNDECIDED) != 0U) {
		apply_hold_output(e, &e->pending);
		e->pending.hold_sent = true;
	}
}

bool eng_position_in_list(const uint16_t *list, uint8_t n, uint16_t pos)
{
	for (uint8_t i = 0; i < n; i++) {
		if (list[i] == pos) {
			return true;
		}
	}
	return false;
}

/* Does interrupting position `pos` count toward a hold for the pending key?
 * Positional-hold: only listed trigger positions count (§28). */
bool eng_interrupt_counts(const struct remappr_pending *p, uint16_t pos)
{
	if (p->bh.trigger_positions != NULL && p->bh.num_trigger_positions > 0U) {
		return eng_position_in_list(p->bh.trigger_positions,
					p->bh.num_trigger_positions, pos);
	}
	return true;
}

/* ---- captured-event replay ----------------------------------------------- */

void eng_capture_event(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	if (e->cap_count >= REMAPPR_BEHAVIOR_CAPTURED_MAX) {
		/* Captured pool exhausted: force the oldest (only) pending
		 * decision fail-open-as-tap to free the queue (its replay drains
		 * the pool). Unless a replayed event opened a new decision, there
		 * is now nothing to wait behind: run this event through the
		 * pipeline instead of parking it in captured[], where nothing
		 * would replay it until some unrelated later decision. */
		eng_force_resolve(e);
		if (!e->pending.active) {
			eng_process_event(e, ev);
			return;
		}
	}
	if (e->cap_count < REMAPPR_BEHAVIOR_CAPTURED_MAX) {
		e->captured[e->cap_count++] = *ev;
	}
}

static void replay_captured(struct remappr_engine *e)
{
	/* Drain the captured FIFO through the pipeline in original order. A
	 * replayed event may itself start a new pending decision and re-capture
	 * the remainder — process_event handles that re-entrantly. */
	struct remappr_key_event batch[REMAPPR_BEHAVIOR_CAPTURED_MAX];
	uint16_t n = e->cap_count;

	if (n == 0U) {
		return;
	}
	memcpy(batch, e->captured, sizeof(batch[0]) * n);
	e->cap_count = 0U;

	for (uint16_t i = 0; i < n; i++) {
		eng_process_event(e, &batch[i]);
	}
}

