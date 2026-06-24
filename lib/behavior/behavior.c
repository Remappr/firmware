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
static void start_tapdance(struct remappr_engine *e, uint16_t pos,
			   const struct remappr_behavior *bh, uint32_t now);
static void resolve_tapdance(struct remappr_engine *e);
static void start_leader(struct remappr_engine *e, uint16_t pos,
			 const struct remappr_behavior *bh, uint32_t now);
static void handle_leader(struct remappr_engine *e,
			  const struct remappr_key_event *ev);
static void leader_cancel(struct remappr_engine *e);

/* ---- output --------------------------------------------------------------
 *
 * The engine keeps a remappr_kbd_state (the NKRO bitmap + a base modifier
 * byte). One-shot (sticky) modifiers are OR'd in at serialize time. Every
 * settled change calls the report callback.
 */

static void emit(struct remappr_engine *e)
{
	/* mod-morph may mask trigger mods out of the report (suppress_mods);
	 * &guilock additionally masks the GUI keys out (gaming, §5.2-I). */
	uint8_t mods = (uint8_t)((e->held_mods | e->sticky_mods) & ~e->suppress_mods);

	if (e->gui_locked) {
		mods &= (uint8_t)~(REMAPPR_MOD_LGUI | REMAPPR_MOD_RGUI);
	}
	remappr_kbd_set_modifiers(&e->out, mods);
	if (e->report_cb != NULL) {
		e->report_cb(e->user, &e->out);
	}
}

/* HID usages 0x04..0x1D are the letters a..z. */
#define REMAPPR_USAGE_IS_LETTER(u) ((u) >= 0x04U && (u) <= 0x1DU)

/* external-firmware Caps Word continuation set: letters, digits, minus, backspace, delete
 * keep the word alive (letters get shifted); anything else ends it. */
static bool caps_word_continues(uint8_t usage)
{
	if (REMAPPR_USAGE_IS_LETTER(usage)) {
		return true;
	}
	if (usage >= 0x1EU && usage <= 0x27U) { /* 1 2 3 4 5 6 7 8 9 0 */
		return true;
	}
	return usage == 0x2DU || /* - (and _ via shift)  */
	       usage == 0x2AU || /* Backspace            */
	       usage == 0x4CU;   /* Delete Forward       */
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

		/* caps_word: this shared path sees every emitted key, so it is
		 * where the modal auto-shift lives. Letters take a position-owned
		 * LSHIFT (undone with the key on release); the first
		 * non-continuation key ends the word (and stays unshifted). */
		if (e->caps_word_active) {
			if (caps_word_continues((uint8_t)usage)) {
				if (REMAPPR_USAGE_IS_LETTER((uint8_t)usage)) {
					e->held_mods |= REMAPPR_MOD_LSHIFT;
					ps->out_mods = (uint8_t)(ps->out_mods |
								 REMAPPR_MOD_LSHIFT);
				}
			} else {
				e->caps_word_active = false;
			}
		}

		/* Remember as the last emitted key + the mods visible alongside it,
		 * so a later KEY_REPEAT can replay it (external-firmware repeat-key). */
		e->last_usage = (uint8_t)usage;
		e->last_mods = (uint8_t)((e->held_mods | e->sticky_mods) &
					 ~e->suppress_mods);

		/* §5.2-D dynamic macro: capture emitted key usages as TAP steps
		 * while a slot is recording (mods / timing are not captured). */
		if (e->rec_active &&
		    e->rec_slot < REMAPPR_BEHAVIOR_DYNMACRO_SLOTS) {
			uint8_t *len = &e->dyn_len[e->rec_slot];

			if (*len < REMAPPR_BEHAVIOR_DYNMACRO_STEPS) {
				e->dyn_steps[e->rec_slot][*len] =
					(struct remappr_macro_step){
						.op = REMAPPR_MACRO_TAP,
						.arg = (uint8_t)usage};
				(*len)++;
			}
		}

		/* This real key press consumes an armed one-shot modifier. */
		if (e->sticky_armed && e->sticky_owner_pos < 0) {
			e->sticky_owner_pos = (int16_t)pos;
		}
	}
	emit(e);
}

/* KEY_REPEAT: replay the last emitted key + the mods active when it fired,
 * held by this position so its release undoes both. No-op until something has
 * been emitted. Does NOT update last_usage/last_mods (so a held repeat key,
 * itself repeated, stays the same key — matching external-firmware). */
static void output_repeat(struct remappr_engine *e, uint16_t pos)
{
	struct remappr_pos_state *ps = &e->pos[pos];
	uint8_t usage = e->last_usage;
	uint8_t mods = e->last_mods;

	if (usage == 0U) {
		return;
	}
	if (mods != 0U) {
		e->held_mods = (uint8_t)(e->held_mods | mods);
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
		ps->has_output = true;
	}
	remappr_kbd_set_key(&e->out, usage, true);
	ps->out_usage = usage;
	ps->has_output = true;

	/* Like any real key press, it consumes an armed one-shot modifier. */
	if (e->sticky_armed && e->sticky_owner_pos < 0) {
		e->sticky_owner_pos = (int16_t)pos;
	}
	emit(e);
}

static void layer_pop(struct remappr_engine *e, uint8_t layer);
static void toggle_layer(struct remappr_engine *e, uint8_t layer);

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
	if (ps->morph_suppress != 0U) {
		e->suppress_mods = (uint8_t)(e->suppress_mods & ~ps->morph_suppress);
		ps->morph_suppress = 0U;
	}
	if (ps->out_mouse) {
		if (e->mouse_cb != NULL) {
			e->mouse_cb(e->mouse_user,
				    (enum remappr_mouse_op)ps->mouse_op,
				    ps->mouse_code, false);
		}
		ps->out_mouse = false;
	}
	if (ps->out_consumer) {
		if (e->consumer_cb != NULL) {
			e->consumer_cb(e->consumer_user, 0U); /* release */
		}
		ps->out_consumer = false;
		ps->consumer_usage = 0U;
	}
	if (ps->out_sysctrl) {
		if (e->sysctrl_cb != NULL) {
			e->sysctrl_cb(e->sysctrl_user, 0U); /* release */
		}
		ps->out_sysctrl = false;
		ps->sysctrl_usage = 0U;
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
	uint16_t ms = bh->tapping_term_ms;

	if (ms == 0U) {
		/* &tunetapterm runtime override wins over the keymap default. */
		ms = e->tap_term_override_ms != 0U ? e->tap_term_override_ms
						   : e->km->default_tapping_term_ms;
	}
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
	} else if (p->bh.type == REMAPPR_BH_LAYER_TAP ||
		   p->bh.type == REMAPPR_BH_LAYER_TAP_TOGGLE) {
		layer_push(e, (uint8_t)p->bh.hold);
		ps->pushed_layer = (int16_t)p->bh.hold;
		ps->has_output = true;
	} else if (p->bh.type == REMAPPR_BH_AUTO_SHIFT) {
		/* Held past the term: emit the shifted form (mods+usage) as a
		 * momentary key. Both the mods and the usage are owned by this
		 * position, so its physical release retracts them together. Set
		 * the mods first so output_usage()'s emit shows mods+key in one
		 * report (no unshifted-key frame). */
		uint8_t mods = (uint8_t)p->bh.hold;

		e->held_mods |= mods;
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
		ps->has_output = true;
		output_usage(e, p->position, (uint8_t)p->bh.tap);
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
	} else if (p->bh.type == REMAPPR_BH_LAYER_TAP ||
		   p->bh.type == REMAPPR_BH_LAYER_TAP_TOGGLE) {
		layer_pop(e, (uint8_t)p->bh.hold);
		ps->pushed_layer = -1;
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
		emit(e);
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

	if (p.bh.type == REMAPPR_BH_LAYER_TAP_TOGGLE) {
		/* Tap of a tap-toggle: flip the layer on/off (persists), no key. */
		toggle_layer(e, (uint8_t)p.bh.hold);
		if (from_release) {
			e->pos[p.position].down = false;
			e->pos[p.position].last_release_us = e->now_us;
		}
		replay_captured(e);
		return;
	}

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
	if (e->td.active) {
		e->stats.forced_resolves++;
		resolve_tapdance(e);
	}
	if (e->leader.active) {
		leader_cancel(e);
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

/* ---- macros (§43.5) -------------------------------------------------------
 *
 * A macro plays an ordered step list to completion: PRESS/RELEASE hold or drop
 * a usage, TAP does both, WAIT pauses until a later tick. At most one macro runs
 * at a time (a second invocation while one is active is ignored). The player
 * owns every key/mod it presses so a config swap (or a malformed unbalanced
 * macro) can never strand output — macro_release_all drops the remainder.
 *
 * Press and release are SEPARATE emit()s, so the host sees discrete keystrokes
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
		remappr_kbd_set_key(&e->out, usage, true);
		if (m->held_key_count < REMAPPR_BEHAVIOR_MACRO_HELD) {
			m->held_keys[m->held_key_count++] = usage;
		}
	}
	emit(e);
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
	emit(e);
}

/* Drop anything the macro still holds (end-of-macro safety / config flush). */
static void macro_release_all(struct remappr_engine *e)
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
		emit(e);
	}
}

/* Run steps until a WAIT pauses playback or the macro ends. */
static void macro_pump(struct remappr_engine *e)
{
	struct remappr_macro_player *m = &e->mac;

	while (m->active) {
		if (m->waiting) {
			if (e->now_us < m->resume_us) {
				return;
			}
			m->waiting = false;
		}
		if (m->step_idx >= m->macro->num_steps) {
			macro_release_all(e);
			m->active = false;
			m->macro = NULL;
			return;
		}

		const struct remappr_macro_step *s =
			&m->macro->steps[m->step_idx++];

		switch (s->op) {
		case REMAPPR_MACRO_TAP:
			macro_press_usage(e, (uint8_t)s->arg);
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
			return;
		default:
			break;
		}
	}
}

static void start_macro(struct remappr_engine *e,
			const struct remappr_behavior *bh)
{
	struct remappr_macro_player *m = &e->mac;

	if (m->active || e->km->macros == NULL ||
	    bh->tap >= e->km->num_macros) {
		return; /* one macro at a time; ignore bad index */
	}
	m->active = true;
	m->waiting = false;
	m->macro = &e->km->macros[bh->tap];
	m->step_idx = 0U;
	m->held_mods = 0U;
	m->held_key_count = 0U;
	macro_pump(e);
}

/* Play an arbitrary macro not in keymap->macros (dynamic record/replay, §5.2-D). */
static void start_macro_direct(struct remappr_engine *e,
			       const struct remappr_macro *m)
{
	struct remappr_macro_player *p = &e->mac;

	if (p->active || m == NULL || m->num_steps == 0U) {
		return;
	}
	p->active = true;
	p->waiting = false;
	p->macro = m;
	p->step_idx = 0U;
	p->held_mods = 0U;
	p->held_key_count = 0U;
	macro_pump(e);
}

/* Resume a WAIT-paused macro when its delay is due. Returns true if it ran. */
static bool macro_tick(struct remappr_engine *e, uint32_t now)
{
	if (e->mac.active && e->mac.waiting && now >= e->mac.resume_us) {
		e->now_us = now;
		macro_pump(e);
		return true;
	}
	return false;
}

/* ---- toggles (§43.6) ------------------------------------------------------
 *
 * Toggle behaviors flip persistent state on each press and ignore the release:
 * TOGGLE_LAYER pushes/pops a layer, KEY_TOGGLE locks a usage down/up. Their
 * output is engine-owned (not position-owned), so it survives the toggling
 * key's release and is cleared on a config flush.
 */

static void toggle_layer(struct remappr_engine *e, uint8_t layer)
{
	uint32_t bit = layer < 32U ? (1U << layer) : 0U;

	if (bit != 0U && (e->toggled_layers & bit) != 0U) {
		layer_pop(e, layer);
		e->toggled_layers &= ~bit;
	} else {
		layer_push(e, layer);
		e->toggled_layers |= bit;
	}
}

static void toggle_key(struct remappr_engine *e, uint8_t usage)
{
	if (usage == 0U) {
		return;
	}
	if (REMAPPR_USAGE_IS_MOD(usage)) {
		uint8_t bit = REMAPPR_USAGE_MOD_BIT(usage);

		if ((e->toggled_mods & bit) != 0U) {
			e->held_mods = (uint8_t)(e->held_mods & ~bit);
			e->toggled_mods = (uint8_t)(e->toggled_mods & ~bit);
		} else {
			e->held_mods |= bit;
			e->toggled_mods = (uint8_t)(e->toggled_mods | bit);
		}
	} else {
		for (uint8_t i = 0; i < e->toggled_key_count; i++) {
			if (e->toggled_keys[i] == usage) {
				remappr_kbd_set_key(&e->out, usage, false);
				e->toggled_keys[i] =
					e->toggled_keys[--e->toggled_key_count];
				emit(e);
				return;
			}
		}
		remappr_kbd_set_key(&e->out, usage, true);
		if (e->toggled_key_count < REMAPPR_BEHAVIOR_MACRO_HELD) {
			e->toggled_keys[e->toggled_key_count++] = usage;
		}
	}
	emit(e);
}

/* Drop every toggle-locked key/mod (config flush). Layers are cleared by the
 * caller's layer_depth reset. */
static void toggles_clear(struct remappr_engine *e)
{
	while (e->toggled_key_count > 0U) {
		remappr_kbd_set_key(&e->out,
				    e->toggled_keys[--e->toggled_key_count],
				    false);
	}
	e->toggled_mods = 0U;
	e->toggled_layers = 0U;
}

/* ---- per-event processing (post-debounce, post-combo) -------------------- */

/* The layer a press is judged against for key-override gating: the top of the
 * momentary stack, else the base layer. */
static uint8_t active_layer_now(const struct remappr_engine *e)
{
	return e->layer_depth > 0U ? e->layer_stack[e->layer_depth - 1U]
				   : e->base_layer;
}

/*
 * Key overrides (§43.5; external-firmware key_overrides). On a plain KEY press, scan the
 * override table: the first rule whose trigger usage + mod predicate (all
 * trigger_mods held, no negative_mods held) + layer gate matches emits its
 * replacement instead. The replacement usage, the added replacement_mods, and
 * the suppressed_mods are all owned by this position (out_usage / out_mods /
 * morph_suppress), so release_pos_output retracts them together on key-up.
 * Returns true when an override fired (the caller then skips the plain emit).
 */
static bool apply_key_override(struct remappr_engine *e, uint16_t pos,
			       uint8_t usage)
{
	const struct remappr_keymap *km = e->km;
	uint8_t mods = (uint8_t)(e->held_mods | e->sticky_mods);
	uint8_t layer = active_layer_now(e);

	if (km->key_overrides == NULL || usage == 0U) {
		return false;
	}

	for (uint8_t i = 0; i < km->num_key_overrides; i++) {
		const struct remappr_key_override *ko = &km->key_overrides[i];
		struct remappr_pos_state *ps = &e->pos[pos];

		if (ko->trigger != usage) {
			continue;
		}
		if ((mods & ko->trigger_mods) != ko->trigger_mods) {
			continue;
		}
		if ((mods & ko->negative_mods) != 0U) {
			continue;
		}
		if (ko->layers != 0U &&
		    (ko->layers & (uint16_t)(1U << layer)) == 0U) {
			continue;
		}

		/* Own the output so this position's release cleans it all up. */
		ps->has_output = true;
		if (ko->suppressed_mods != 0U) {
			ps->morph_suppress = ko->suppressed_mods;
			e->suppress_mods =
				(uint8_t)(e->suppress_mods | ko->suppressed_mods);
		}
		if (ko->replacement_mods != 0U) {
			e->held_mods |= ko->replacement_mods;
			ps->out_mods =
				(uint8_t)(ps->out_mods | ko->replacement_mods);
		}
		/* Set mods/suppression first so the emit shows the replacement
		 * with its final modifier picture in one report. */
		output_usage(e, pos, ko->replacement);
		return true;
	}
	return false;
}

/* &altrepeat (§5.2-D): the directional "opposite" of a usage. Symmetric — each
 * pair maps both ways; returns 0 when the key has no alternate. This table is
 * the extension point for more reversible keys. */
static uint8_t alt_repeat_of(uint8_t usage)
{
	static const uint8_t pairs[][2] = {
		{0x4FU, 0x50U}, /* Right     <-> Left      */
		{0x52U, 0x51U}, /* Up        <-> Down      */
		{0x4BU, 0x4EU}, /* Page Up   <-> Page Down */
		{0x4AU, 0x4DU}, /* Home      <-> End       */
		{0x2AU, 0x4CU}, /* Backspace <-> Delete    */
	};

	for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
		if (pairs[i][0] == usage) {
			return pairs[i][1];
		}
		if (pairs[i][1] == usage) {
			return pairs[i][0];
		}
	}
	return 0U;
}

/* &guilock / &secure (§5.2-I): apply a lock action to a boolean state. */
static bool lock_apply(bool cur, uint8_t action)
{
	switch (action) {
	case REMAPPR_LOCK_OFF:
		return false;
	case REMAPPR_LOCK_ON:
		return true;
	default: /* REMAPPR_LOCK_TOGGLE */
		return !cur;
	}
}

/*
 * Apply one (possibly composite) behavior on a press at `pos`. This is the
 * §43.3 invocation primitive: composite behaviors (mod-morph now; tap-dance /
 * macros later) select a sub-behavior and recurse through here, so every type
 * runs the same pipeline (output ownership, layer push, sticky, tap-hold).
 * `prev_input`/`have_prev` are the input timing captured before this press
 * (for require_prior_idle); they are threaded into recursive sub-invocations.
 */
static void apply_behavior(struct remappr_engine *e, uint16_t pos,
			   const struct remappr_behavior *bh,
			   const struct remappr_key_event *ev,
			   uint32_t prev_input, bool have_prev)
{
	struct remappr_pos_state *ps = &e->pos[pos];

	/* &secure (§5.2-I): while locked, swallow every behavior except a SECURE
	 * key (so it can unlock). */
	if (e->secure_locked && bh->type != REMAPPR_BH_SECURE) {
		return;
	}

	switch (bh->type) {
	case REMAPPR_BH_KEY:
		consume_sticky_layer(e);
		if (!apply_key_override(e, pos, (uint8_t)bh->tap)) {
			output_usage(e, pos, bh->tap);
		}
		break;
	case REMAPPR_BH_KEY_MODS: {
		/* Hold `hold` mods while `tap` is down (one-slot chord, §5.2-A). Set the
		 * mods first so output_usage's single emit shows mods+key together; both
		 * are owned by this position, so release_pos_output retracts them. */
		uint8_t mods = (uint8_t)bh->hold;

		consume_sticky_layer(e);
		if (mods != 0U) {
			e->held_mods |= mods;
			ps->out_mods = (uint8_t)(ps->out_mods | mods);
			ps->has_output = true;
		}
		output_usage(e, pos, bh->tap);
		break;
	}
	case REMAPPR_BH_MOD_TAP:
	case REMAPPR_BH_LAYER_TAP:
	case REMAPPR_BH_AUTO_SHIFT: {
		uint32_t qt = MS_US(bh->quick_tap_ms);
		uint32_t ri = MS_US(bh->require_prior_idle_ms);

		/* quick_tap: re-press of this key within the window = tap. */
		if (bh->quick_tap_ms != 0U &&
		    (ev->time_us - ps->last_release_us) <= qt) {
			consume_sticky_layer(e);
			output_usage(e, pos, bh->tap);
			break;
		}
		/* require_prior_idle: typing fast suppresses the hold. */
		if (bh->require_prior_idle_ms != 0U && have_prev &&
		    (ev->time_us - prev_input) < ri) {
			consume_sticky_layer(e);
			output_usage(e, pos, bh->tap);
			break;
		}
		start_pending(e, pos, bh, ev->time_us);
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
	case REMAPPR_BH_LAYER_MOD: {
		/* Momentary layer + held mods (§5.2-B): push the layer and assert the
		 * mods, both owned by this position so its release pops / clears them. */
		uint8_t mods = (uint8_t)bh->tap;

		layer_push(e, (uint8_t)bh->hold);
		ps->pushed_layer = (int16_t)bh->hold;
		if (mods != 0U) {
			e->held_mods |= mods;
			ps->out_mods = (uint8_t)(ps->out_mods | mods);
		}
		ps->has_output = true;
		emit(e);
		break;
	}
	case REMAPPR_BH_LAYER_TAP_TOGGLE:
		/* Tap-hold: hold past term = momentary layer; tap = toggle it (§5.2-B).
		 * The split runs through the shared tap-hold pending machinery. */
		start_pending(e, pos, bh, ev->time_us);
		break;
	case REMAPPR_BH_LAYER_LOCK:
		/* Pin the current top layer until re-pressed (§5.2-B). */
		toggle_layer(e, active_layer_now(e));
		break;
	case REMAPPR_BH_TO_SAVED:
		/* Set the base layer like TO, then signal the app to persist it. */
		e->base_layer = (uint8_t)bh->hold;
		if (e->base_persist_cb != NULL) {
			e->base_persist_cb(e->base_persist_user, (uint8_t)bh->hold);
		}
		break;
	case REMAPPR_BH_GUI_LOCK:
		/* Mask / unmask the GUI keys from the report (§5.2-I). */
		e->gui_locked = lock_apply(e->gui_locked, (uint8_t)bh->tap);
		emit(e); /* the GUI mask may change a currently-held report */
		break;
	case REMAPPR_BH_SECURE:
		/* Lock / unlock key input (§5.2-I). Reached even while locked. */
		e->secure_locked = lock_apply(e->secure_locked, (uint8_t)bh->tap);
		break;
	case REMAPPR_BH_TUNE_TERM:
		/* Runtime override of the tap/hold term (0 = back to keymap default). */
		e->tap_term_override_ms = bh->tap;
		break;
	case REMAPPR_BH_UNICODE:
		/* Emit a Unicode codepoint via the app's input-method sink (§5.2-E). */
		consume_sticky_layer(e);
		if (e->unicode_cb != NULL) {
			e->unicode_cb(e->unicode_user, (uint32_t)bh->tap);
		}
		break;
	case REMAPPR_BH_AUTOCORRECT:
		/* Toggle the on-device autocorrect flag; signal the new state (§5.2-E). */
		e->autocorrect_enabled =
			lock_apply(e->autocorrect_enabled, (uint8_t)bh->tap);
		if (e->autocorrect_cb != NULL) {
			e->autocorrect_cb(e->autocorrect_user, e->autocorrect_enabled);
		}
		break;
	case REMAPPR_BH_AUTO_LAYER:
		/* Toggle the auto mouse-layer (§5.2-B). Turning it off pops the layer
		 * if it is currently active. */
		if (e->auto_layer_on && e->auto_layer == (uint8_t)bh->hold) {
			e->auto_layer_on = false;
			if (e->auto_layer_pushed) {
				layer_pop(e, e->auto_layer);
				e->auto_layer_pushed = false;
			}
		} else {
			e->auto_layer = (uint8_t)bh->hold;
			e->auto_layer_on = true;
		}
		break;
	case REMAPPR_BH_MACRO_RECORD: {
		/* Toggle recording into a dynamic-macro slot (§5.2-D). */
		uint8_t slot = (uint8_t)bh->tap;

		if (slot >= REMAPPR_BEHAVIOR_DYNMACRO_SLOTS) {
			break;
		}
		if (e->rec_active && e->rec_slot == slot) {
			e->rec_active = false; /* stop this slot */
		} else {
			e->rec_slot = slot;
			e->dyn_len[slot] = 0U; /* record fresh */
			e->rec_active = true;
		}
		break;
	}
	case REMAPPR_BH_MACRO_PLAY: {
		/* Replay a recorded dynamic-macro slot (§5.2-D). */
		uint8_t slot = (uint8_t)bh->tap;

		if (slot >= REMAPPR_BEHAVIOR_DYNMACRO_SLOTS) {
			break;
		}
		consume_sticky_layer(e);
		e->dyn_macro[slot].steps = e->dyn_steps[slot];
		e->dyn_macro[slot].num_steps = e->dyn_len[slot];
		e->dyn_macro[slot].flags = 0U;
		start_macro_direct(e, &e->dyn_macro[slot]);
		break;
	}
	case REMAPPR_BH_PERIPHERAL:
		/* Forward a peripheral verb to the app's driver sink (§5.2-J). */
		consume_sticky_layer(e);
		if (e->peripheral_cb != NULL) {
			e->peripheral_cb(e->peripheral_user,
					 (enum remappr_peripheral_kind)bh->tap,
					 bh->hold);
		}
		break;
	case REMAPPR_BH_CONSUMER:
		/* Consumer-page media key. Assert the usage now; the matching
		 * release (usage 0) fires from the release path when this position
		 * lifts, mirroring REMAPPR_BH_MOUSE's two-edge handling. */
		consume_sticky_layer(e);
		ps->consumer_usage = bh->tap;
		ps->out_consumer = true;
		ps->has_output = true;
		if (e->consumer_cb != NULL) {
			e->consumer_cb(e->consumer_user, bh->tap);
		}
		break;
	case REMAPPR_BH_SYS_CTRL:
		/* GD System Control (power/sleep/wake). Two-edge like
		 * REMAPPR_BH_CONSUMER: assert the usage now, release (usage 0)
		 * fires from the release path when this position lifts. */
		consume_sticky_layer(e);
		ps->sysctrl_usage = bh->tap;
		ps->out_sysctrl = true;
		ps->has_output = true;
		if (e->sysctrl_cb != NULL) {
			e->sysctrl_cb(e->sysctrl_user, bh->tap);
		}
		break;
	case REMAPPR_BH_MOD_MORPH: {
		/* `hold` = trigger mod mask; morph iff all those mods are held.
		 * sub[0] = unmorphed, sub[1] = morphed (§43.3). */
		uint8_t trig = (uint8_t)bh->hold;
		bool morphed = trig != 0U && (e->held_mods & trig) == trig;
		const struct remappr_behavior *sub =
			remappr_keymap_sub(e->km, bh, morphed ? 1U : 0U);

		if (sub == NULL) {
			break;
		}
		/* Optionally drop the trigger mods from the report while morphed
		 * (external-firmware-style), restored when this position releases. */
		if (morphed &&
		    (bh->flags & REMAPPR_BHF_MORPH_SUPPRESS_MODS) != 0U) {
			ps->morph_suppress = trig;
			e->suppress_mods = (uint8_t)(e->suppress_mods | trig);
		}
		apply_behavior(e, pos, sub, ev, prev_input, have_prev);
		break;
	}
	case REMAPPR_BH_TAP_DANCE:
		start_tapdance(e, pos, bh, ev->time_us);
		break;
	case REMAPPR_BH_LEADER:
		/* Open leader capture; the following keys form the sequence. */
		start_leader(e, pos, bh, ev->time_us);
		break;
	case REMAPPR_BH_MACRO:
		consume_sticky_layer(e);
		start_macro(e, bh);
		break;
	case REMAPPR_BH_TOGGLE_LAYER:
		toggle_layer(e, (uint8_t)bh->hold);
		break;
	case REMAPPR_BH_KEY_TOGGLE:
		consume_sticky_layer(e);
		toggle_key(e, (uint8_t)bh->tap);
		break;
	case REMAPPR_BH_KEY_REPEAT:
		consume_sticky_layer(e);
		output_repeat(e, pos);
		break;
	case REMAPPR_BH_ALT_REPEAT: {
		/* Emit the directional opposite of the last emitted key (§5.2-D), with
		 * the mods that were live alongside it, held by this position. */
		uint8_t alt = alt_repeat_of(e->last_usage);
		uint8_t mods = e->last_mods;

		consume_sticky_layer(e);
		if (alt == 0U) {
			break;
		}
		if (mods != 0U) {
			e->held_mods |= mods;
			ps->out_mods = (uint8_t)(ps->out_mods | mods);
			ps->has_output = true;
		}
		output_usage(e, pos, alt);
		break;
	}
	case REMAPPR_BH_CAPS_WORD:
		/* Toggle the modal auto-shift; emits nothing itself. */
		e->caps_word_active = !e->caps_word_active;
		break;
	case REMAPPR_BH_SYSTEM:
		/* Momentary device action; fired on press via the app sink. */
		if (e->system_cb != NULL) {
			e->system_cb(e->system_user,
				     (enum remappr_system_action)bh->tap);
		}
		break;
	case REMAPPR_BH_MOUSE:
		/* Press edge now; the matching release edge fires from
		 * release_pos_output when this position lifts. */
		consume_sticky_layer(e);
		ps->mouse_op = (uint8_t)bh->tap;
		ps->mouse_code = (uint8_t)bh->hold;
		ps->out_mouse = true;
		ps->has_output = true;
		if (e->mouse_cb != NULL) {
			e->mouse_cb(e->mouse_user, (enum remappr_mouse_op)bh->tap,
				    (uint8_t)bh->hold, true);
		}
		break;
	case REMAPPR_BH_OUTPUT:
		/* Momentary connectivity action; fired on press via the app sink. */
		if (e->output_cb != NULL) {
			e->output_cb(e->output_user,
				     (enum remappr_output_action)bh->tap,
				     (uint8_t)bh->hold);
		}
		break;
	case REMAPPR_BH_LIGHTING:
		/* Momentary lighting verb; fired on press via the app sink. */
		if (e->lighting_cb != NULL) {
			struct remappr_lighting_event lev = {
				.action = (uint8_t)bh->tap,
				.target = (uint8_t)bh->hold,
				.hue = bh->tapping_term_ms,
				.sat = (uint8_t)bh->quick_tap_ms,
				.val = (uint8_t)bh->require_prior_idle_ms,
			};

			e->lighting_cb(e->lighting_user, &lev);
		}
		break;
	case REMAPPR_BH_NONE:
	case REMAPPR_BH_TRANS:
	default:
		break;
	}
}

/* ---- conditional layers (§44.3 tri-layer) -------------------------------- */

/* Is `layer` currently active by any mechanism the resolver scans? */
static bool layer_is_active(struct remappr_engine *e, uint8_t layer)
{
	for (uint8_t i = 0; i < e->layer_depth; i++) {
		if (e->layer_stack[i] == layer) {
			return true;
		}
	}
	if (e->sticky_layer >= 0 && (uint8_t)e->sticky_layer == layer) {
		return true;
	}
	return e->base_layer == layer;
}

/* All of a conditional's if-layers active right now? */
static bool cond_holds(struct remappr_engine *e,
		       const struct remappr_conditional *c)
{
	for (uint8_t i = 0; i < c->num_if; i++) {
		if (!layer_is_active(e, c->if_layers[i])) {
			return false;
		}
	}
	return c->num_if > 0U;
}

/*
 * Reconcile auto-pushed conditional layers against the current active set.
 * Iterates to a fixed point so a then-layer that completes another condition
 * (chaining) settles in one call; bounded by the conditional count. Run before
 * resolve_cell so a press sees the right layer — the only consumer of the set.
 */
static void recompute_conditionals(struct remappr_engine *e)
{
	if (e->km == NULL || e->km->num_conditionals == 0U) {
		return;
	}
	for (uint8_t pass = 0; pass < e->km->num_conditionals; pass++) {
		bool changed = false;

		for (uint8_t i = 0; i < e->km->num_conditionals; i++) {
			const struct remappr_conditional *c =
				&e->km->conditionals[i];
			bool hold = cond_holds(e, c);
			bool active = (e->cond_active & (1U << i)) != 0U;

			if (hold && !active) {
				layer_push(e, c->then_layer);
				e->cond_active |= (1U << i);
				changed = true;
			} else if (!hold && active) {
				layer_pop(e, c->then_layer);
				e->cond_active &= ~(1U << i);
				changed = true;
			}
		}
		if (!changed) {
			break;
		}
	}
}

static void on_press(struct remappr_engine *e,
		     const struct remappr_key_event *ev)
{
	const struct remappr_behavior *bh;

	recompute_conditionals(e);
	bh = resolve_cell(e, ev->position);
	struct remappr_pos_state *ps = &e->pos[ev->position];
	uint32_t prev_input = e->last_input_us;
	bool have_prev = e->have_input;

	e->last_input_us = ev->time_us;
	e->have_input = true;
	ps->down = true;

	if (bh == NULL) {
		return;
	}

	apply_behavior(e, ev->position, bh, ev, prev_input, have_prev);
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

/* ---- tap-dance (§43.4) ----------------------------------------------------
 *
 * A tap-dance counts presses of one position within an inter-tap window. The
 * window restarts on each tap; when it lapses (or another key interrupts), the
 * dance fires sub[count-1] (clamped to the last sub) as a complete tap. The key
 * is treated as not held at fire time — multi-tap dances are tap-only in v1.
 */

static uint32_t tapdance_window_us(struct remappr_engine *e,
				   const struct remappr_behavior *bh)
{
	uint16_t ms = bh->tapping_term_ms != 0U ? bh->tapping_term_ms
						: e->km->default_tapping_term_ms;
	return MS_US(ms);
}

static void start_tapdance(struct remappr_engine *e, uint16_t pos,
			   const struct remappr_behavior *bh, uint32_t now)
{
	e->td.active = true;
	e->td.position = pos;
	e->td.bh = *bh;
	e->td.count = 1U;
	e->td.key_down = true;
	e->td.deadline_us = now + tapdance_window_us(e, bh);
}

static void resolve_tapdance(struct remappr_engine *e)
{
	struct remappr_tapdance td = e->td; /* copy: apply may re-enter */
	uint8_t idx;
	const struct remappr_behavior *sub;

	e->td.active = false;

	if (td.bh.sub_count == 0U) {
		return;
	}
	idx = (uint8_t)(td.count - 1U);
	if (idx >= td.bh.sub_count) {
		idx = (uint8_t)(td.bh.sub_count - 1U); /* clamp to last */
	}
	sub = remappr_keymap_sub(e->km, &td.bh, idx);
	if (sub == NULL) {
		return;
	}

	/* Fire as a complete tap: the dance has already ended physically. */
	struct remappr_key_event ev = {
		.position = td.position,
		.pressed = true,
		.time_us = e->now_us,
	};

	apply_behavior(e, td.position, sub, &ev, e->last_input_us, e->have_input);
	release_pos_output(e, td.position);
	e->pos[td.position].down = false;
	e->pos[td.position].last_release_us = e->now_us;
}

/* Handle an event while a tap-dance is counting. */
static void handle_tapdance(struct remappr_engine *e,
			    const struct remappr_key_event *ev)
{
	struct remappr_tapdance *td = &e->td;

	if (ev->position == td->position) {
		if (ev->pressed) {
			td->count++;
			td->key_down = true;
			td->deadline_us = ev->time_us +
					  tapdance_window_us(e, &td->bh);
		} else {
			td->key_down = false; /* await more taps or the window */
		}
		return;
	}

	/* Another key pressed => the dance ends now; then process that key. */
	if (ev->pressed) {
		resolve_tapdance(e);
		process_event(e, ev);
		return;
	}

	/* Release of some other (pre-existing) key: handle it, keep dancing. */
	on_release(e, ev);
}

/* ---- leader sequences (§43.5) -------------------------------------------- */

static void start_leader(struct remappr_engine *e, uint16_t pos,
			 const struct remappr_behavior *bh, uint32_t now)
{
	/* `tap` carries the per-key window in ms (0 => keymap default). */
	uint16_t ms = bh->tap != 0U ? (uint16_t)bh->tap
				    : e->km->default_tapping_term_ms;

	e->leader.active = true;
	e->leader.position = pos;
	e->leader.len = 0U;
	e->leader.window_us = MS_US(ms);
	e->leader.deadline_us = now + e->leader.window_us;
}

static void leader_cancel(struct remappr_engine *e)
{
	/* Captured keys never typed (they were swallowed), so there is nothing
	 * to retract — just close the sequence. */
	e->leader.active = false;
	e->leader.len = 0U;
}

/* Fire a matched sequence's output as one complete tap, owned by the leader
 * position (mirrors resolve_tapdance's apply+release). */
static void leader_fire(struct remappr_engine *e,
			const struct remappr_behavior *out)
{
	struct remappr_behavior bh = *out; /* copy: apply may re-enter */
	uint16_t pos = e->leader.position;
	struct remappr_key_event ev = {
		.position = pos,
		.pressed = true,
		.time_us = e->now_us,
	};

	e->leader.active = false;
	e->leader.len = 0U;

	apply_behavior(e, pos, &bh, &ev, e->last_input_us, e->have_input);
	release_pos_output(e, pos);
	e->pos[pos].down = false;
}

/* The HID usage a pressed key contributes to a leader sequence, or 0 if the key
 * is not a plain typing key (which aborts the sequence). */
static uint8_t leader_usage_of(struct remappr_engine *e, uint16_t pos)
{
	const struct remappr_behavior *bh = resolve_cell(e, pos);

	if (bh == NULL) {
		return 0U;
	}
	switch (bh->type) {
	case REMAPPR_BH_KEY:
	case REMAPPR_BH_MOD_TAP:
	case REMAPPR_BH_LAYER_TAP:
	case REMAPPR_BH_AUTO_SHIFT:
		return (uint8_t)bh->tap;
	default:
		return 0U;
	}
}

static void handle_leader(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	uint8_t usage;
	bool prefix = false;

	/* Leader keys never type: swallow every release (incl. the leader key's
	 * own) while capturing. */
	if (!ev->pressed) {
		e->pos[ev->position].down = false;
		return;
	}

	usage = leader_usage_of(e, ev->position);
	if (usage == 0U || e->leader.len >= REMAPPR_BEHAVIOR_LEADER_MAX) {
		leader_cancel(e);
		return;
	}

	e->leader.buf[e->leader.len++] = usage;
	e->leader.deadline_us = ev->time_us + e->leader.window_us;

	for (uint8_t i = 0; i < e->km->num_leaders; i++) {
		const struct remappr_leader_seq *s = &e->km->leaders[i];
		bool match = s->num_usages >= e->leader.len;

		for (uint8_t k = 0; match && k < e->leader.len; k++) {
			if (s->usages[k] != e->leader.buf[k]) {
				match = false;
			}
		}
		if (!match) {
			continue;
		}
		if (s->num_usages == e->leader.len) {
			leader_fire(e, &s->output); /* exact match */
			return;
		}
		prefix = true; /* buffer is a proper prefix of this sequence */
	}

	if (!prefix) {
		leader_cancel(e); /* no sequence starts with this buffer */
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

	if (e->td.active) {
		handle_tapdance(e, ev);
		return;
	}

	if (e->leader.active) {
		handle_leader(e, ev);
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
	if (e->td.active && now >= e->td.deadline_us) {
		e->now_us = e->td.deadline_us;
		resolve_tapdance(e);
	}
	if (e->leader.active && now >= e->leader.deadline_us) {
		e->now_us = e->leader.deadline_us;
		leader_cancel(e); /* window lapsed before a sequence completed */
	}
	(void)macro_tick(e, now);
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

void remappr_engine_set_system_cb(struct remappr_engine *e,
				  remappr_system_cb cb, void *user)
{
	e->system_cb = cb;
	e->system_user = user;
}

void remappr_engine_set_mouse_cb(struct remappr_engine *e,
				 remappr_mouse_cb cb, void *user)
{
	e->mouse_cb = cb;
	e->mouse_user = user;
}

void remappr_engine_set_output_cb(struct remappr_engine *e,
				  remappr_output_cb cb, void *user)
{
	e->output_cb = cb;
	e->output_user = user;
}

void remappr_engine_set_lighting_cb(struct remappr_engine *e,
				    remappr_lighting_cb cb, void *user)
{
	e->lighting_cb = cb;
	e->lighting_user = user;
}

void remappr_engine_set_base_persist_cb(struct remappr_engine *e,
					remappr_base_persist_cb cb, void *user)
{
	e->base_persist_cb = cb;
	e->base_persist_user = user;
}

void remappr_engine_set_unicode_cb(struct remappr_engine *e,
				   remappr_unicode_cb cb, void *user)
{
	e->unicode_cb = cb;
	e->unicode_user = user;
}

void remappr_engine_set_autocorrect_cb(struct remappr_engine *e,
				       remappr_autocorrect_cb cb, void *user)
{
	e->autocorrect_cb = cb;
	e->autocorrect_user = user;
}

void remappr_engine_pointer_active(struct remappr_engine *e, uint32_t now_us)
{
	if (!e->auto_layer_on) {
		return;
	}
	if (!e->auto_layer_pushed) {
		layer_push(e, e->auto_layer);
		e->auto_layer_pushed = true;
		emit(e);
	}
	e->auto_layer_deadline_us =
		now_us + MS_US(REMAPPR_BEHAVIOR_AUTO_LAYER_IDLE_MS);
}

void remappr_engine_set_peripheral_cb(struct remappr_engine *e,
				      remappr_peripheral_cb cb, void *user)
{
	e->peripheral_cb = cb;
	e->peripheral_user = user;
}

void remappr_engine_set_consumer_cb(struct remappr_engine *e,
				    remappr_consumer_cb cb, void *user)
{
	e->consumer_cb = cb;
	e->consumer_user = user;
}

void remappr_engine_set_sysctrl_cb(struct remappr_engine *e,
				   remappr_sysctrl_cb cb, void *user)
{
	e->sysctrl_cb = cb;
	e->sysctrl_user = user;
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
		if (e->td.active && now_us >= e->td.deadline_us) {
			timers_tick(e, now_us);
			again = true;
		}
		if (e->leader.active && now_us >= e->leader.deadline_us) {
			timers_tick(e, now_us);
			again = true;
		}
		if (macro_tick(e, now_us)) {
			again = true;
		}
		/* §5.2-B auto mouse-layer: pop once the pointer has been idle. */
		if (e->auto_layer_on && e->auto_layer_pushed &&
		    now_us >= e->auto_layer_deadline_us) {
			layer_pop(e, e->auto_layer);
			e->auto_layer_pushed = false;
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
	e->td.active = false;
	e->leader.active = false;
	e->leader.len = 0U;
	if (e->mac.active) {
		macro_release_all(e);
		e->mac.active = false;
		e->mac.waiting = false;
		e->mac.macro = NULL;
	}

	/* All-keys-up: drop every output and layer so no state straddles the
	 * two configs. */
	remappr_kbd_reset(&e->out);
	e->held_mods = 0U;
	e->suppress_mods = 0U;
	e->sticky_mods = 0U;
	e->sticky_armed = false;
	e->sticky_owner_pos = -1;
	e->sticky_layer = -1;
	toggles_clear(e);
	e->caps_word_active = false;
	e->last_usage = 0U;
	e->last_mods = 0U;
	e->cond_active = 0U;
	e->layer_depth = 0U;
	e->base_layer = 0U;
	for (uint16_t i = 0; i < REMAPPR_BEHAVIOR_POSITIONS_MAX; i++) {
		e->pos[i].down = false;
		e->pos[i].has_output = false;
		e->pos[i].out_usage = 0U;
		e->pos[i].out_mods = 0U;
		e->pos[i].pushed_layer = -1;
		e->pos[i].retro_pending = false;
		e->pos[i].morph_suppress = 0U;
		e->pos[i].out_mouse = false;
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
