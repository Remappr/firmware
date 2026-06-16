/*
 * Remappr behavior engine — pure C (see include/remappr/behavior.h).
 *
 * One event-driven engine: raw key events in, settled HID keyboard state out.
 * The §28 pipeline is applied in order
 *
 *     raw -> debounce -> combos -> tap-hold -> sticky -> layers -> keymap -> HID
 *
 * Time is injected (remappr_engine_tick); the core touches no Zephyr API, so it
 * runs and is fuzzed on native_sim. All state is in the caller-owned engine
 * struct — no allocation.
 *
 * Decision model: at most one tap-hold decision is "pending" at a time. Events
 * arriving while it is undecided are CAPTURED (held, in order) and RELEASED back
 * through the pipeline once it resolves (§28 capture/release contract). Nested
 * tap-holds resolve sequentially as captured events replay. Pool exhaustion
 * force-resolves the pending decision fail-open-as-tap and counts it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior.h>

#include <string.h>

/* µs helpers — config times are in ms. */
#define MS_US(ms) ((uint32_t)(ms) * 1000U)

static void process_event(struct remappr_engine *e,
			  const struct remappr_key_event *ev);

/* ---- output --------------------------------------------------------------
 *
 * The engine keeps a remappr_kbd_state (the NKRO bitmap + a base modifier
 * byte). One-shot (sticky) modifiers are OR'd in at serialize time. Every
 * settled change calls the report callback.
 */

static void emit(struct remappr_engine *e)
{
	remappr_kbd_set_modifiers(&e->out,
				  (uint8_t)(e->held_mods | e->sticky_mods));
	if (e->report_cb != NULL) {
		e->report_cb(e->user, &e->out);
	}
}

/* Push a usage/modifier into the report, recording who owns it so the matching
 * release can undo exactly this. owner_pos==UINT16_MAX means "not pos-owned"
 * (used by retro taps which manage their own release inline).
 */
static void output_usage(struct remappr_engine *e, uint16_t pos, uint8_t usage)
{
	struct remappr_pos_state *ps = &e->pos[pos];

	if (REMAPPR_USAGE_IS_MOD(usage)) {
		uint8_t bit = REMAPPR_USAGE_MOD_BIT(usage);

		e->held_mods |= bit;
		ps->out_mods = (uint8_t)(ps->out_mods | bit);
		ps->has_output = true;
	} else if (usage != 0U) {
		remappr_kbd_set_key(&e->out, (uint8_t)usage, true);
		ps->out_usage = (uint8_t)usage;
		ps->has_output = true;

		/* This real key press consumes an armed one-shot modifier. */
		if (e->sticky_armed && e->sticky_owner_pos < 0) {
			e->sticky_owner_pos = (int16_t)pos;
		}
	}
	emit(e);
}

static void layer_pop(struct remappr_engine *e, uint8_t layer);

static void release_pos_output(struct remappr_engine *e, uint16_t pos)
{
	struct remappr_pos_state *ps = &e->pos[pos];

	if (ps->out_usage != 0U) {
		remappr_kbd_set_key(&e->out, ps->out_usage, false);
		ps->out_usage = 0U;
	}
	if (ps->out_mods != 0U) {
		e->held_mods = (uint8_t)(e->held_mods & ~ps->out_mods);
		ps->out_mods = 0U;
	}
	if (ps->pushed_layer >= 0) {
		layer_pop(e, (uint8_t)ps->pushed_layer);
		ps->pushed_layer = -1;
	}
	ps->has_output = false;

	/* One-shot modifier: clear once the key that consumed it releases. */
	if (e->sticky_owner_pos == (int16_t)pos) {
		e->sticky_mods = 0U;
		e->sticky_armed = false;
		e->sticky_owner_pos = -1;
	}
	emit(e);
}

/* ---- layers --------------------------------------------------------------- */

static void layer_push(struct remappr_engine *e, uint8_t layer)
{
	if (e->layer_depth < REMAPPR_BEHAVIOR_LAYER_STACK) {
		e->layer_stack[e->layer_depth++] = layer;
	}
}

static void layer_pop(struct remappr_engine *e, uint8_t layer)
{
	/* Remove the topmost occurrence of `layer`, shifting the rest down. */
	for (int i = (int)e->layer_depth - 1; i >= 0; i--) {
		if (e->layer_stack[i] == layer) {
			for (int j = i; j < (int)e->layer_depth - 1; j++) {
				e->layer_stack[j] = e->layer_stack[j + 1];
			}
			e->layer_depth--;
			return;
		}
	}
}

/*
 * Resolve a position to a behavior using the active layer stack: scan pushed
 * momentary layers top-down, then a one-shot layer, then the base. The first
 * non-transparent cell wins (TRANS falls through, everything else is opaque).
 */
static const struct remappr_behavior *
resolve_cell(struct remappr_engine *e, uint16_t pos)
{
	const struct remappr_behavior *bh;

	for (int i = (int)e->layer_depth - 1; i >= 0; i--) {
		bh = remappr_keymap_cell(e->km, e->layer_stack[i], pos);
		if (bh != NULL && bh->type != REMAPPR_BH_TRANS) {
			return bh;
		}
	}
	if (e->sticky_layer >= 0) {
		bh = remappr_keymap_cell(e->km, (uint8_t)e->sticky_layer, pos);
		if (bh != NULL && bh->type != REMAPPR_BH_TRANS) {
			return bh;
		}
	}
	return remappr_keymap_cell(e->km, e->base_layer, pos);
}

/* ---- tap-hold ------------------------------------------------------------- */

static uint32_t tapping_term_us(struct remappr_engine *e,
				const struct remappr_behavior *bh)
{
	uint16_t ms = bh->tapping_term_ms != 0U ? bh->tapping_term_ms
					        : e->km->default_tapping_term_ms;
	return MS_US(ms);
}

/* Consume any armed one-shot layer now that a key has produced output. */
static void consume_sticky_layer(struct remappr_engine *e)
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
		emit(e);
	} else if (p->bh.type == REMAPPR_BH_LAYER_TAP) {
		layer_push(e, (uint8_t)p->bh.hold);
		ps->pushed_layer = (int16_t)p->bh.hold;
		ps->has_output = true;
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
		emit(e);
	} else if (p->bh.type == REMAPPR_BH_LAYER_TAP) {
		layer_pop(e, (uint8_t)p->bh.hold);
		ps->pushed_layer = -1;
	}
}

static void replay_captured(struct remappr_engine *e);

static void resolve_as_hold(struct remappr_engine *e)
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

static void resolve_as_tap(struct remappr_engine *e, bool from_release)
{
	struct remappr_pending p = e->pending;

	e->pending.active = false;

	if (p.hold_sent) {
		undo_hold_output(e, &p);
	}

	consume_sticky_layer(e);

	if (from_release) {
		/* Key already physically up: emit a complete tap. */
		output_usage(e, p.position, (uint16_t)p.bh.tap);
		release_pos_output(e, p.position);
		e->pos[p.position].down = false;
		e->pos[p.position].last_release_us = e->now_us;
	} else {
		/* Still held: press now, release on the physical release. */
		output_usage(e, p.position, (uint16_t)p.bh.tap);
	}

	replay_captured(e);
}

/* Force the pending decision (if any) to a tap — used on pool exhaustion and
 * queue overflow so a dropped event can never strand a tap-hold wait (§24). */
static void force_resolve(struct remappr_engine *e)
{
	if (e->pending.active) {
		e->stats.forced_resolves++;
		resolve_as_tap(e, false);
	}
}

static void start_pending(struct remappr_engine *e, uint16_t pos,
			  const struct remappr_behavior *bh, uint32_t now)
{
	e->pending.active = true;
	e->pending.position = pos;
	e->pending.bh = *bh;
	e->pending.press_time_us = now;
	e->pending.deadline_us = now + tapping_term_us(e, bh);
	e->pending.hold_sent = false;
	e->pending.interrupted = false;
	e->pending.interrupt_pos = 0U;

	if ((bh->flags & REMAPPR_BHF_HOLD_WHILE_UNDECIDED) != 0U) {
		apply_hold_output(e, &e->pending);
		e->pending.hold_sent = true;
	}
}

static bool position_in_list(const uint16_t *list, uint8_t n, uint16_t pos)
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
static bool interrupt_counts(const struct remappr_pending *p, uint16_t pos)
{
	if (p->bh.trigger_positions != NULL && p->bh.num_trigger_positions > 0U) {
		return position_in_list(p->bh.trigger_positions,
					p->bh.num_trigger_positions, pos);
	}
	return true;
}

/* ---- captured-event replay ----------------------------------------------- */

static void capture_event(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	if (e->cap_count >= REMAPPR_BEHAVIOR_CAPTURED_MAX) {
		/* Captured pool exhausted: force the oldest (only) pending
		 * decision fail-open-as-tap to free the queue, then retry. */
		force_resolve(e);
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
	uint8_t n = e->cap_count;

	if (n == 0U) {
		return;
	}
	memcpy(batch, e->captured, sizeof(batch[0]) * n);
	e->cap_count = 0U;

	for (uint8_t i = 0; i < n; i++) {
		process_event(e, &batch[i]);
	}
}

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
		    position_in_list(c->positions, c->num_positions, pos)) {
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
		layer_push(e, (uint8_t)o->hold);
		cs->pushed_layer = (int16_t)o->hold;
		break;
	default:
		break;
	}
	emit(e);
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
		layer_pop(e, (uint8_t)cs->pushed_layer);
	}
	cs->active = false;
	cs->out_usage = 0U;
	cs->out_mods = 0U;
	cs->pushed_layer = -1;
	emit(e);
}

static int active_combo_with_member(struct remappr_engine *e, uint16_t pos)
{
	for (uint8_t i = 0; i < e->km->num_combos; i++) {
		if (e->combo[i].active &&
		    position_in_list(e->km->combos[i].positions,
				     e->km->combos[i].num_positions, pos)) {
			return (int)i;
		}
	}
	return -1;
}

/* Replay every captured combo candidate as an ordinary event (combo failed or
 * timed out). The flushing guard stops combos_try from re-capturing them. */
static void combo_flush_all(struct remappr_engine *e)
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
		process_event(e, &batch[i]);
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
		if (!position_in_list(c->positions, c->num_positions,
				      e->combo_cap[i].position)) {
			batch[n++] = e->combo_cap[i];
		}
	}
	e->combo_cap_count = 0U;
	e->combo_capturing = false;

	e->combo_flushing = true;
	for (uint8_t i = 0; i < n; i++) {
		process_event(e, &batch[i]);
	}
	e->combo_flushing = false;
}

/*
 * Combos front stage. Returns true if it consumed `ev`. Presses that touch a
 * candidate combo are captured until the combo completes (fire), a non-combo
 * key arrives, a captured key releases, or the window expires (flush as normal).
 */
static bool combos_try(struct remappr_engine *e,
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
				combo_flush_all(e); /* includes this event */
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
				    position_in_list(c->positions,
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
		combo_flush_all(e);
		return false; /* let this release process normally */
	}
	return false;
}

/* ---- per-event processing (post-debounce, post-combo) -------------------- */

static void on_press(struct remappr_engine *e,
		     const struct remappr_key_event *ev)
{
	const struct remappr_behavior *bh = resolve_cell(e, ev->position);
	struct remappr_pos_state *ps = &e->pos[ev->position];
	uint32_t prev_input = e->last_input_us;
	bool have_prev = e->have_input;

	e->last_input_us = ev->time_us;
	e->have_input = true;
	ps->down = true;

	if (bh == NULL) {
		return;
	}

	switch (bh->type) {
	case REMAPPR_BH_KEY:
		consume_sticky_layer(e);
		output_usage(e, ev->position, bh->tap);
		break;
	case REMAPPR_BH_MOD_TAP:
	case REMAPPR_BH_LAYER_TAP: {
		uint32_t qt = MS_US(bh->quick_tap_ms);
		uint32_t ri = MS_US(bh->require_prior_idle_ms);

		/* quick_tap: re-press of this key within the window = tap. */
		if (bh->quick_tap_ms != 0U &&
		    (ev->time_us - ps->last_release_us) <= qt) {
			consume_sticky_layer(e);
			output_usage(e, ev->position, bh->tap);
			break;
		}
		/* require_prior_idle: typing fast suppresses the hold. */
		if (bh->require_prior_idle_ms != 0U && have_prev &&
		    (ev->time_us - prev_input) < ri) {
			consume_sticky_layer(e);
			output_usage(e, ev->position, bh->tap);
			break;
		}
		start_pending(e, ev->position, bh, ev->time_us);
		break;
	}
	case REMAPPR_BH_MOMENTARY:
		layer_push(e, (uint8_t)bh->hold);
		ps->pushed_layer = (int16_t)bh->hold;
		ps->has_output = true;
		break;
	case REMAPPR_BH_TO:
		e->base_layer = (uint8_t)bh->hold;
		break;
	case REMAPPR_BH_STICKY_MOD:
		e->sticky_mods = (uint8_t)(e->sticky_mods | (uint8_t)bh->hold);
		e->sticky_armed = true;
		break;
	case REMAPPR_BH_STICKY_LAYER:
		e->sticky_layer = (int16_t)bh->hold;
		break;
	case REMAPPR_BH_NONE:
	case REMAPPR_BH_TRANS:
	default:
		break;
	}
}

static void on_release(struct remappr_engine *e,
		       const struct remappr_key_event *ev)
{
	struct remappr_pos_state *ps = &e->pos[ev->position];
	bool do_retro;
	uint8_t retro_usage;

	if (!ps->down) {
		return; /* spurious release / already handled */
	}

	do_retro = ps->retro_pending &&
		   (ps->retro_seq == e->press_seq);
	retro_usage = ps->retro_usage;
	ps->retro_pending = false;

	release_pos_output(e, ev->position);
	ps->down = false;
	ps->last_release_us = ev->time_us;

	if (do_retro) {
		/* Salvage a held-alone hold as a tap (§28). */
		output_usage(e, ev->position, retro_usage);
		release_pos_output(e, ev->position);
	}
}

/* Handle an event while a tap-hold decision is pending (capture/resolve). */
static void handle_pending(struct remappr_engine *e,
			   const struct remappr_key_event *ev)
{
	struct remappr_pending *p = &e->pending;

	/* The pending key's own release before a decision => tap. */
	if (ev->position == p->position && !ev->pressed) {
		resolve_as_tap(e, true);
		return;
	}

	if (ev->pressed) {
		bool counts = interrupt_counts(p, ev->position);

		if (counts) {
			p->interrupted = true;
			p->interrupt_pos = ev->position;
		}

		switch (p->bh.flavor) {
		case REMAPPR_TH_HOLD_PREFERRED:
		case REMAPPR_TH_TAP_UNLESS_INTR:
			if (counts) {
				resolve_as_hold(e);
				process_event(e, ev); /* now no pending */
				return;
			}
			capture_event(e, ev);
			return;
		case REMAPPR_TH_BALANCED:
		case REMAPPR_TH_TAP_PREFERRED:
		default:
			/* Wait for the interrupt key's release (balanced) or
			 * the term (both); capture meanwhile. */
			capture_event(e, ev);
			return;
		}
	}

	/* Release of some other key while undecided. */
	if (p->bh.flavor == REMAPPR_TH_BALANCED && p->interrupted &&
	    ev->position == p->interrupt_pos) {
		resolve_as_hold(e);
		process_event(e, ev);
		return;
	}
	capture_event(e, ev);
}

static void process_event(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	e->now_us = ev->time_us;

	if (e->pending.active) {
		handle_pending(e, ev);
		return;
	}

	if (combos_try(e, ev)) {
		return;
	}

	if (ev->pressed) {
		e->press_seq++;
		on_press(e, ev);
	} else {
		on_release(e, ev);
	}
}

/* ---- debounce -------------------------------------------------------------
 *
 * Per-key asymmetric eager-press / defer-release (§28): a press is reported on
 * the first edge; a release is held back until the contact is stable for the
 * release window. A re-press inside the window cancels the deferred release
 * (bounce). Deferred releases fire from remappr_engine_tick / _pump.
 */

static void debounce_feed(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	struct remappr_debounce *d = &e->deb[ev->position];

	if (ev->pressed) {
		uint32_t pw = MS_US(e->km->press_debounce_ms);

		/* Re-press cancels a pending release (bounce filtered out). */
		if (d->release_pending) {
			d->release_pending = false;
			return; /* key never actually went up */
		}
		if (pw == 0U) {
			process_event(e, ev);
		} else {
			/* Eager-press is the default; a non-zero press window
			 * would defer here. Treated as eager for simplicity. */
			process_event(e, ev);
		}
	} else {
		uint32_t rw = MS_US(e->km->release_debounce_ms);

		if (rw == 0U) {
			process_event(e, ev);
		} else {
			d->release_pending = true;
			d->release_deadline_us = ev->time_us + rw;
		}
	}
}

/* Fire any deferred releases that are due at or before `now`. */
static void debounce_tick(struct remappr_engine *e, uint32_t now)
{
	for (uint16_t pos = 0; pos < REMAPPR_BEHAVIOR_POSITIONS_MAX; pos++) {
		struct remappr_debounce *d = &e->deb[pos];

		if (d->release_pending && now >= d->release_deadline_us) {
			struct remappr_key_event rel = {
				.position = pos,
				.pressed = false,
				.time_us = d->release_deadline_us,
			};
			d->release_pending = false;
			process_event(e, &rel);
		}
	}
}

/* ---- timers (tap-hold + combo) ------------------------------------------- */

static void timers_tick(struct remappr_engine *e, uint32_t now)
{
	if (e->combo_capturing && now >= e->combo_deadline_us) {
		combo_flush_all(e);
	}
	if (e->pending.active && now >= e->pending.deadline_us) {
		e->now_us = e->pending.deadline_us;
		if (e->pending.bh.flavor == REMAPPR_TH_TAP_UNLESS_INTR) {
			resolve_as_tap(e, false);
		} else {
			resolve_as_hold(e);
		}
	}
}

/* ---- public API ----------------------------------------------------------- */

void remappr_engine_init(struct remappr_engine *e,
			 const struct remappr_keymap *km,
			 remappr_report_cb cb, void *user)
{
	memset(e, 0, sizeof(*e));
	e->km = km;
	e->report_cb = cb;
	e->user = user;
	e->base_layer = 0U;
	e->sticky_layer = -1;
	e->sticky_owner_pos = -1;
	remappr_kbd_reset(&e->out);
	for (uint16_t i = 0; i < REMAPPR_BEHAVIOR_POSITIONS_MAX; i++) {
		e->pos[i].pushed_layer = -1;
	}
}

int remappr_engine_post(struct remappr_engine *e,
			const struct remappr_key_event *ev)
{
	if (e->inq_count < REMAPPR_BEHAVIOR_EVENT_QUEUE) {
		e->inq[e->inq_tail] = *ev;
		e->inq_tail = (uint16_t)((e->inq_tail + 1U) %
					 REMAPPR_BEHAVIOR_EVENT_QUEUE);
		e->inq_count++;
		return 0;
	}

	/* Queue full. Never-drop-release policy (§24): force-resolve the
	 * pending decision so nothing strands, then apply drop policy. */
	force_resolve(e);

	if (ev->pressed) {
		/* Drop the incoming (newest) press. */
		e->stats.dropped_presses++;
		return -1;
	}

	/* Incoming release: evict the newest queued press to make room so the
	 * release is never lost. */
	for (int n = (int)e->inq_count - 1; n >= 0; n--) {
		uint16_t i = (uint16_t)((e->inq_head + n) %
					REMAPPR_BEHAVIOR_EVENT_QUEUE);
		if (e->inq[i].pressed) {
			/* Shift later entries down over the evicted press. */
			for (int m = n; m < (int)e->inq_count - 1; m++) {
				uint16_t a = (uint16_t)((e->inq_head + m) %
						REMAPPR_BEHAVIOR_EVENT_QUEUE);
				uint16_t b = (uint16_t)((e->inq_head + m + 1) %
						REMAPPR_BEHAVIOR_EVENT_QUEUE);
				e->inq[a] = e->inq[b];
			}
			e->inq_tail = (uint16_t)((e->inq_tail +
					REMAPPR_BEHAVIOR_EVENT_QUEUE - 1U) %
					REMAPPR_BEHAVIOR_EVENT_QUEUE);
			e->inq_count--;
			e->stats.dropped_presses++;
			/* Now enqueue the release. */
			e->inq[e->inq_tail] = *ev;
			e->inq_tail = (uint16_t)((e->inq_tail + 1U) %
						 REMAPPR_BEHAVIOR_EVENT_QUEUE);
			e->inq_count++;
			return -1;
		}
	}

	/* No press to evict (queue is all releases): admit anyway by dropping
	 * the oldest, counting it loudly. */
	e->inq_head = (uint16_t)((e->inq_head + 1U) %
				 REMAPPR_BEHAVIOR_EVENT_QUEUE);
	e->inq_count--;
	e->stats.dropped_releases++;
	e->inq[e->inq_tail] = *ev;
	e->inq_tail = (uint16_t)((e->inq_tail + 1U) %
				 REMAPPR_BEHAVIOR_EVENT_QUEUE);
	e->inq_count++;
	return -1;
}

void remappr_engine_pump(struct remappr_engine *e, uint32_t now_us)
{
	while (e->inq_count > 0U) {
		struct remappr_key_event ev = e->inq[e->inq_head];

		e->inq_head = (uint16_t)((e->inq_head + 1U) %
					 REMAPPR_BEHAVIOR_EVENT_QUEUE);
		e->inq_count--;

		/* Fire any timers that come due before this event. */
		timers_tick(e, ev.time_us);
		debounce_tick(e, ev.time_us);

		debounce_feed(e, &ev);
	}

	remappr_engine_tick(e, now_us);
}

void remappr_engine_tick(struct remappr_engine *e, uint32_t now_us)
{
	/* Process due timers in time order until none remain due. */
	bool again = true;

	e->now_us = now_us;
	while (again) {
		again = false;

		/* Earliest due deadline among combo / pending / debounce. */
		if (e->combo_capturing && now_us >= e->combo_deadline_us) {
			combo_flush_all(e);
			again = true;
		}
		if (e->pending.active && now_us >= e->pending.deadline_us) {
			timers_tick(e, now_us);
			again = true;
		}
		for (uint16_t pos = 0; pos < REMAPPR_BEHAVIOR_POSITIONS_MAX;
		     pos++) {
			struct remappr_debounce *d = &e->deb[pos];

			if (d->release_pending &&
			    now_us >= d->release_deadline_us) {
				struct remappr_key_event rel = {
					.position = pos,
					.pressed = false,
					.time_us = d->release_deadline_us,
				};
				d->release_pending = false;
				process_event(e, &rel);
				again = true;
			}
		}
	}
	e->now_us = now_us;
}

void remappr_engine_key(struct remappr_engine *e, uint16_t position,
			bool pressed, uint32_t time_us)
{
	struct remappr_key_event ev = {
		.position = position,
		.pressed = pressed,
		.time_us = time_us,
	};

	(void)remappr_engine_post(e, &ev);
	remappr_engine_pump(e, time_us);
}

void remappr_engine_set_keymap(struct remappr_engine *e,
			       const struct remappr_keymap *km)
{
	/* Config-flush (§19): resolve anything in flight so no decision strands
	 * across the swap. */
	force_resolve(e);
	if (e->combo_capturing) {
		combo_flush_all(e);
	}

	/* All-keys-up: drop every output and layer so no state straddles the
	 * two configs. */
	remappr_kbd_reset(&e->out);
	e->held_mods = 0U;
	e->sticky_mods = 0U;
	e->sticky_armed = false;
	e->sticky_owner_pos = -1;
	e->sticky_layer = -1;
	e->layer_depth = 0U;
	e->base_layer = 0U;
	for (uint16_t i = 0; i < REMAPPR_BEHAVIOR_POSITIONS_MAX; i++) {
		e->pos[i].down = false;
		e->pos[i].has_output = false;
		e->pos[i].out_usage = 0U;
		e->pos[i].out_mods = 0U;
		e->pos[i].pushed_layer = -1;
		e->pos[i].retro_pending = false;
	}
	emit(e); /* settled all-keys-up report */

	e->km = km;
	e->generation++;
}

bool remappr_engine_set_base_layer(struct remappr_engine *e, uint8_t layer)
{
	/* Reject an out-of-range layer so a bad app request is a no-op, not a
	 * silent fall-through to empty cells. */
	if (e->km == NULL || layer >= e->km->num_layers) {
		return false;
	}
	/* Same effect as a REMAPPR_BH_TO with no key: switch the base for keys
	 * pressed from now on. Held positions still release exactly what they
	 * emitted (per-position record), so no output strands across the swap.
	 * Call between events (engine is single-threaded). */
	e->base_layer = layer;
	return true;
}
