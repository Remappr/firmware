/*
 * Remappr behavior engine — INTERNAL shared declarations (not a public API).
 *
 * The engine is one cohesive pipeline, but at ~2200 lines it is split across
 * several translation units for navigability (behavior.c core + behavior_*.c
 * feature modules). The functions that cross those TU boundaries lose their
 * `static` and are declared here with an `eng_` prefix so the generic engine
 * names (emit, layer_push, process_event, ...) do not leak into the firmware's
 * global symbol namespace. Module-private helpers stay `static` in their own TU.
 *
 * Engine state lives entirely in the caller-owned struct remappr_engine
 * (see <remappr/behavior.h>) — there are no file-scope statics to share.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BEHAVIOR_INTERNAL_H_
#define REMAPPR_BEHAVIOR_INTERNAL_H_

#include <remappr/behavior.h>

/* µs helpers — config times are in ms. */
#define MS_US(ms) ((uint32_t)(ms) * 1000U)

/* Wrap-safe µs deadline test: true once @p now has reached @p deadline. The
 * injected clock is a free-running u32 µs count (it wraps every ~71.6 min), so a plain `now >= deadline` misfires for any deadline armed
 * across the wrap. The signed difference is exact while the two are within
 * 2^31 µs (~35 min) of each other — every engine deadline is < 66 s out. */
static inline bool eng_due(uint32_t now, uint32_t deadline)
{
	return (int32_t)(now - deadline) >= 0;
}

/* Wrap-safe "@p a is earlier than @p b", for picking the nearer deadline. */
static inline bool eng_before(uint32_t a, uint32_t b)
{
	return (int32_t)(a - b) < 0;
}

/* Is @p layer an index the active keymap actually has? Blob layer fields are
 * u16, so an out-of-range target is ignored rather than pushed / switched to
 * (a TO to a missing layer would leave every cell unresolvable). */
static inline bool eng_layer_valid(const struct remappr_engine *e, uint16_t layer)
{
	return e->km != NULL && layer < e->km->num_layers;
}

/* ---- core (behavior.c): output, layers, dispatch, event pump --------------
 * Defined in behavior.c, called by the feature modules below. */
void eng_emit(struct remappr_engine *e);
void eng_output_usage(struct remappr_engine *e, uint16_t pos, uint8_t usage);
void eng_output_repeat(struct remappr_engine *e, uint16_t pos);
void eng_release_pos_output(struct remappr_engine *e, uint16_t pos);
void eng_layer_push(struct remappr_engine *e, uint8_t layer);
void eng_layer_pop(struct remappr_engine *e, uint8_t layer);
/* Push @p layer owned by @p pos (popped by its release); a no-op for an
 * out-of-range layer so the position never records a layer it did not push. */
void eng_push_owned_layer(struct remappr_engine *e, uint16_t pos, uint16_t layer);
void eng_toggle_layer(struct remappr_engine *e, uint16_t layer);
const struct remappr_behavior *eng_resolve_cell(struct remappr_engine *e,
						uint16_t pos);
void eng_apply_behavior(struct remappr_engine *e, uint16_t pos,
			const struct remappr_behavior *bh,
			const struct remappr_key_event *ev,
			uint32_t prev_input, bool have_prev);
void eng_on_release(struct remappr_engine *e,
		    const struct remappr_key_event *ev);
void eng_process_event(struct remappr_engine *e,
		       const struct remappr_key_event *ev);
/* Close a one-shot invocation at @p pos (encoder detent, leader match, tap-dance
 * fire): it has no physical release of its own, so anything the behavior left
 * waiting on one is finished here — a tap-hold decision resolves as its tap, a
 * macro paused for release runs on — then the position's output is released. */
void eng_one_shot_release(struct remappr_engine *e, uint16_t pos);

/* ---- shared (behavior_shared.c): helpers every family calls -------------- */
/* Consume any armed one-shot layer now that a key has produced output. */
void eng_consume_sticky_layer(struct remappr_engine *e);
/* Force every decision in flight (tap-hold, tap-dance, leader) to its
 * fail-open outcome: pool exhaustion, queue overflow, config flush (§24). */
void eng_force_resolve(struct remappr_engine *e);
bool eng_position_in_list(const uint16_t *list, uint8_t n, uint16_t pos);

/* ---- behavior families ----------------------------------------------------
 *
 * Each family the image builds (REMAPPR_BEHAVIOR_HAS_*) declares its TU's
 * entry points and the inline hooks the core reads its state through. A family
 * built out has neither TU nor state, so its hooks are no-ops that report
 * nothing in flight: the core calls them unconditionally. */
// pattern-check: skip — Null Object hooks, one real and one no-op set per family

/* ---- tap-hold (behavior_taphold.c) --------------------------------------- */
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
void eng_resolve_as_hold(struct remappr_engine *e);
void eng_resolve_as_tap(struct remappr_engine *e, bool from_release);
void eng_start_pending(struct remappr_engine *e, uint16_t pos,
		       const struct remappr_behavior *bh, uint32_t now);
bool eng_interrupt_counts(const struct remappr_pending *p, uint16_t pos);
void eng_capture_event(struct remappr_engine *e,
		       const struct remappr_key_event *ev);

static inline bool eng_pending_active(const struct remappr_engine *e)
{
	return e->pending.active;
}

static inline bool eng_pending_at(const struct remappr_engine *e, uint16_t pos)
{
	return e->pending.active && e->pending.position == pos;
}

static inline uint32_t eng_pending_deadline(const struct remappr_engine *e)
{
	return e->pending.deadline_us;
}

/* The term can still decide: a decision is open, and its key did not come up in
 * time for a tap. One that did, with its release still in the debounce, is left
 * to that release; a bounce cancels it and the term decides after all. */
static inline bool eng_pending_timed(const struct remappr_engine *e)
{
	const struct remappr_pos_state *ps = &e->pos[e->pending.position];

	return e->pending.active &&
	       !(ps->release_pending &&
		 eng_before(ps->release_deadline_us - MS_US(e->km->release_debounce_ms),
			    e->pending.deadline_us));
}

/* The decision's term lapsed: hold, or tap for tap-unless-interrupted. */
static inline bool eng_pending_tick(struct remappr_engine *e, uint32_t now)
{
	if (!eng_pending_timed(e) || !eng_due(now, e->pending.deadline_us)) {
		return false;
	}
	e->now_us = e->pending.deadline_us;
	if (e->pending.bh.flavor == REMAPPR_TH_TAP_UNLESS_INTR) {
		eng_resolve_as_tap(e, false);
	} else {
		eng_resolve_as_hold(e);
	}
	return true;
}

/* A releasing position's retro tap: due iff its hold resolved alone and no
 * press followed (press_seq unchanged). Clears the record either way. */
static inline bool eng_retro_take(const struct remappr_engine *e,
				  struct remappr_pos_state *ps, uint8_t *usage)
{
	bool due = ps->retro_pending && (ps->retro_seq == e->press_seq);

	*usage = ps->retro_usage;
	ps->retro_pending = false;
	return due;
}

static inline void eng_retro_clear(struct remappr_pos_state *ps)
{
	ps->retro_pending = false;
}

static inline void eng_set_tap_term_override(struct remappr_engine *e, uint16_t ms)
{
	e->tap_term_override_ms = ms;
}
#else
static inline void eng_resolve_as_tap(struct remappr_engine *e, bool from_release)
{
	(void)e;
	(void)from_release;
}

static inline void eng_start_pending(struct remappr_engine *e, uint16_t pos,
				     const struct remappr_behavior *bh, uint32_t now)
{
	(void)e;
	(void)pos;
	(void)bh;
	(void)now;
}

static inline bool eng_pending_active(const struct remappr_engine *e)
{
	(void)e;
	return false;
}

static inline bool eng_pending_at(const struct remappr_engine *e, uint16_t pos)
{
	(void)e;
	(void)pos;
	return false;
}

static inline uint32_t eng_pending_deadline(const struct remappr_engine *e)
{
	(void)e;
	return 0U;
}

static inline bool eng_pending_timed(const struct remappr_engine *e)
{
	(void)e;
	return false;
}

static inline bool eng_pending_tick(struct remappr_engine *e, uint32_t now)
{
	(void)e;
	(void)now;
	return false;
}

static inline bool eng_retro_take(const struct remappr_engine *e,
				  struct remappr_pos_state *ps, uint8_t *usage)
{
	(void)e;
	(void)ps;
	*usage = 0U;
	return false;
}

static inline void eng_retro_clear(struct remappr_pos_state *ps)
{
	(void)ps;
}

static inline void eng_set_tap_term_override(struct remappr_engine *e, uint16_t ms)
{
	(void)e;
	(void)ms;
}
#endif /* REMAPPR_BEHAVIOR_HAS_TAP_HOLD */

/* ---- combos (behavior_combos.c) ------------------------------------------ */
#if REMAPPR_BEHAVIOR_HAS_COMBOS
bool eng_combos_try(struct remappr_engine *e,
		    const struct remappr_key_event *ev);
void eng_combo_flush_all(struct remappr_engine *e);

static inline bool eng_combo_capturing(const struct remappr_engine *e)
{
	return e->combo_capturing;
}

static inline uint32_t eng_combo_deadline(const struct remappr_engine *e)
{
	return e->combo_deadline_us;
}

/* The formation window lapsed: the capture ends. */
static inline bool eng_combo_tick(struct remappr_engine *e, uint32_t now)
{
	if (!e->combo_capturing || !eng_due(now, e->combo_deadline_us)) {
		return false;
	}
	e->now_us = e->combo_deadline_us;
	eng_combo_flush_all(e);
	return true;
}

/* Config flush: forget which combos were held (their outputs went with the
 * report, mods and layers). */
static inline void eng_combos_forget(struct remappr_engine *e)
{
	for (uint16_t i = 0; i < REMAPPR_BEHAVIOR_COMBO_MAX; i++) {
		e->combo[i] = (struct remappr_combo_state){.pushed_layer = -1};
	}
}
#else
static inline bool eng_combos_try(struct remappr_engine *e,
				  const struct remappr_key_event *ev)
{
	(void)e;
	(void)ev;
	return false;
}

static inline void eng_combo_flush_all(struct remappr_engine *e)
{
	(void)e;
}

static inline bool eng_combo_capturing(const struct remappr_engine *e)
{
	(void)e;
	return false;
}

static inline uint32_t eng_combo_deadline(const struct remappr_engine *e)
{
	(void)e;
	return 0U;
}

static inline bool eng_combo_tick(struct remappr_engine *e, uint32_t now)
{
	(void)e;
	(void)now;
	return false;
}

static inline void eng_combos_forget(struct remappr_engine *e)
{
	(void)e;
}
#endif /* REMAPPR_BEHAVIOR_HAS_COMBOS */

/* ---- macro player (behavior_macro_player.c) ------------------------------
 * Plays keymap macros, dynamic-macro slots, Unicode sequences and autocorrect
 * corrections. */
#if REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER
void eng_macro_release_all(struct remappr_engine *e);
void eng_macro_pos_released(struct remappr_engine *e, uint16_t pos);
void eng_start_macro_direct(struct remappr_engine *e, uint16_t pos,
			    const struct remappr_macro *m);
bool eng_macro_tick(struct remappr_engine *e, uint32_t now);
/* Run the active macro's steps until it pauses or ends. */
void eng_macro_pump(struct remappr_engine *e);

static inline bool eng_macro_waiting(const struct remappr_engine *e)
{
	return e->mac.active && e->mac.waiting;
}

static inline uint32_t eng_macro_resume(const struct remappr_engine *e)
{
	return e->mac.resume_us;
}

/* Config flush: stop playback and drop what the macro holds. */
static inline void eng_macro_quiesce(struct remappr_engine *e)
{
	if (!e->mac.active) {
		return;
	}
	eng_macro_release_all(e);
	e->mac.active = false;
	e->mac.waiting = false;
	e->mac.macro = NULL;
}
#else
static inline void eng_macro_pos_released(struct remappr_engine *e, uint16_t pos)
{
	(void)e;
	(void)pos;
}

static inline bool eng_macro_tick(struct remappr_engine *e, uint32_t now)
{
	(void)e;
	(void)now;
	return false;
}

static inline bool eng_macro_waiting(const struct remappr_engine *e)
{
	(void)e;
	return false;
}

static inline uint32_t eng_macro_resume(const struct remappr_engine *e)
{
	(void)e;
	return 0U;
}

static inline void eng_macro_quiesce(struct remappr_engine *e)
{
	(void)e;
}
#endif /* REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER */

/* ---- macros + dynamic macros (behavior_macros.c) -------------------------- */
#if REMAPPR_BEHAVIOR_HAS_MACROS
void eng_start_macro(struct remappr_engine *e, uint16_t pos,
		     const struct remappr_behavior *bh);

/* §5.2-D: an emitted key usage becomes a TAP step while a slot is recording
 * (mods / timing are not captured). */
static inline void eng_dynmacro_capture(struct remappr_engine *e, uint8_t usage)
{
	if (!e->rec_active || e->rec_slot >= REMAPPR_BEHAVIOR_DYNMACRO_SLOTS) {
		return;
	}
	uint8_t *len = &e->dyn_len[e->rec_slot];

	if (*len < REMAPPR_BEHAVIOR_DYNMACRO_STEPS) {
		e->dyn_steps[e->rec_slot][*len] = (struct remappr_macro_step){
			.op = REMAPPR_MACRO_TAP, .arg = usage};
		(*len)++;
	}
}

/* &recordmacro: toggle recording into @p slot, fresh each time it starts. */
static inline void eng_dynmacro_record(struct remappr_engine *e, uint8_t slot)
{
	if (slot >= REMAPPR_BEHAVIOR_DYNMACRO_SLOTS) {
		return;
	}
	if (e->rec_active && e->rec_slot == slot) {
		e->rec_active = false; /* stop this slot */
		return;
	}
	e->rec_slot = slot;
	e->dyn_len[slot] = 0U; /* record fresh */
	e->rec_active = true;
}

/* Config flush: stop recording. The steps recorded so far stay, as on a stop press. */
static inline void eng_dynmacro_quiesce(struct remappr_engine *e)
{
	e->rec_active = false;
}

/* &playmacro: replay recorded @p slot from @p pos. */
static inline void eng_dynmacro_play(struct remappr_engine *e, uint16_t pos,
				     uint8_t slot)
{
	if (slot >= REMAPPR_BEHAVIOR_DYNMACRO_SLOTS) {
		return;
	}
	eng_consume_sticky_layer(e);
	e->dyn_macro[slot].steps = e->dyn_steps[slot];
	e->dyn_macro[slot].num_steps = e->dyn_len[slot];
	e->dyn_macro[slot].flags = 0U;
	eng_start_macro_direct(e, pos, &e->dyn_macro[slot]);
}
#else
static inline void eng_start_macro(struct remappr_engine *e, uint16_t pos,
				   const struct remappr_behavior *bh)
{
	(void)e;
	(void)pos;
	(void)bh;
}

static inline void eng_dynmacro_capture(struct remappr_engine *e, uint8_t usage)
{
	(void)e;
	(void)usage;
}

static inline void eng_dynmacro_record(struct remappr_engine *e, uint8_t slot)
{
	(void)e;
	(void)slot;
}

static inline void eng_dynmacro_play(struct remappr_engine *e, uint16_t pos,
				     uint8_t slot)
{
	(void)e;
	(void)pos;
	(void)slot;
}

static inline void eng_dynmacro_quiesce(struct remappr_engine *e)
{
	(void)e;
}
#endif /* REMAPPR_BEHAVIOR_HAS_MACROS */

#if defined(CONFIG_REMAPPR_AUTOCORRECT)
/* ---- autocorrect (behavior_autocorrect.c), §5.2-E ------------------------- */
/* Feed one emitted key usage; plays a correction when the dictionary fires. */
void eng_autocorrect_on_key(struct remappr_engine *e, uint16_t pos, uint8_t usage);
/* Break the typed run (word boundary handled by the caller, layer/cursor moves). */
void eng_autocorrect_reset(struct remappr_engine *e);
/* Bind a dictionary; a blob that fails validation disables correction. */
void eng_autocorrect_set_dict(struct remappr_engine *e, const uint8_t *dict,
			      size_t len);
#endif

/* ---- Unicode emitter (behavior_unicode.c) -------------------------------- */
#if REMAPPR_BEHAVIOR_HAS_UNICODE
/* Build the per-OS keystroke sequence for @p cp into @p steps (capacity
 * REMAPPR_BEHAVIOR_UNICODE_STEPS); returns the step count, 0 when the mode emits
 * nothing. Split out from the emitter so the sequences are unit-testable without
 * running a whole engine. */
uint16_t eng_unicode_build(struct remappr_macro_step *steps, uint16_t cp,
			   uint8_t mode);
/* Build and play the sequence for @p cp, invoked from @p pos. */
void eng_unicode_emit(struct remappr_engine *e, uint16_t pos, uint16_t cp);

static inline void eng_unicode_set_mode(struct remappr_engine *e, uint8_t mode)
{
	e->unicode_mode = mode;
}

static inline uint8_t eng_unicode_get_mode(const struct remappr_engine *e)
{
	return e->unicode_mode;
}
#else
static inline void eng_unicode_emit(struct remappr_engine *e, uint16_t pos,
				    uint16_t cp)
{
	(void)e;
	(void)pos;
	(void)cp;
}

static inline void eng_unicode_set_mode(struct remappr_engine *e, uint8_t mode)
{
	(void)e;
	(void)mode;
}

static inline uint8_t eng_unicode_get_mode(const struct remappr_engine *e)
{
	(void)e;
	return REMAPPR_UNICODE_NONE;
}
#endif /* REMAPPR_BEHAVIOR_HAS_UNICODE */

/* ---- conditional layers (behavior_conditionals.c) ------------------------ */
#if REMAPPR_BEHAVIOR_HAS_CONDITIONALS
void eng_recompute_conditionals(struct remappr_engine *e);

static inline void eng_cond_forget(struct remappr_engine *e)
{
	e->cond_active = 0U;
}
#else
static inline void eng_recompute_conditionals(struct remappr_engine *e)
{
	(void)e;
}

static inline void eng_cond_forget(struct remappr_engine *e)
{
	(void)e;
}
#endif /* REMAPPR_BEHAVIOR_HAS_CONDITIONALS */

/* ---- tap-dance + leader sequences (behavior_sequences.c) ----------------- */
#if REMAPPR_BEHAVIOR_HAS_SEQUENCES
void eng_start_tapdance(struct remappr_engine *e, uint16_t pos,
			const struct remappr_behavior *bh, uint32_t now);
void eng_resolve_tapdance(struct remappr_engine *e);
void eng_handle_tapdance(struct remappr_engine *e,
			 const struct remappr_key_event *ev);
void eng_start_leader(struct remappr_engine *e, uint16_t pos,
		      const struct remappr_behavior *bh, uint32_t now);
void eng_leader_cancel(struct remappr_engine *e);
void eng_handle_leader(struct remappr_engine *e,
		       const struct remappr_key_event *ev);

static inline bool eng_tapdance_active(const struct remappr_engine *e)
{
	return e->td.active;
}

static inline bool eng_tapdance_at(const struct remappr_engine *e, uint16_t pos)
{
	return e->td.active && e->td.position == pos;
}

static inline uint32_t eng_tapdance_deadline(const struct remappr_engine *e)
{
	return e->td.deadline_us;
}

/* The inter-tap window lapsed: fire the dance. */
static inline bool eng_tapdance_tick(struct remappr_engine *e, uint32_t now)
{
	if (!e->td.active || !eng_due(now, e->td.deadline_us)) {
		return false;
	}
	e->now_us = e->td.deadline_us;
	eng_resolve_tapdance(e);
	return true;
}

static inline bool eng_leader_active(const struct remappr_engine *e)
{
	return e->leader.active;
}

static inline bool eng_leader_at(const struct remappr_engine *e, uint16_t pos)
{
	return e->leader.active && e->leader.position == pos;
}

static inline uint32_t eng_leader_deadline(const struct remappr_engine *e)
{
	return e->leader.deadline_us;
}

/* The per-key window lapsed before a sequence completed. */
static inline bool eng_leader_tick(struct remappr_engine *e, uint32_t now)
{
	if (!e->leader.active || !eng_due(now, e->leader.deadline_us)) {
		return false;
	}
	e->now_us = e->leader.deadline_us;
	eng_leader_cancel(e);
	return true;
}

/* Config flush: drop any dance or sequence in flight. */
static inline void eng_sequences_forget(struct remappr_engine *e)
{
	e->td.active = false;
	e->leader.active = false;
	e->leader.len = 0U;
}
#else
static inline void eng_start_tapdance(struct remappr_engine *e, uint16_t pos,
				      const struct remappr_behavior *bh, uint32_t now)
{
	(void)e;
	(void)pos;
	(void)bh;
	(void)now;
}

static inline void eng_resolve_tapdance(struct remappr_engine *e)
{
	(void)e;
}

static inline void eng_handle_tapdance(struct remappr_engine *e,
				       const struct remappr_key_event *ev)
{
	(void)e;
	(void)ev;
}

static inline void eng_start_leader(struct remappr_engine *e, uint16_t pos,
				    const struct remappr_behavior *bh, uint32_t now)
{
	(void)e;
	(void)pos;
	(void)bh;
	(void)now;
}

static inline void eng_leader_cancel(struct remappr_engine *e)
{
	(void)e;
}

static inline void eng_handle_leader(struct remappr_engine *e,
				     const struct remappr_key_event *ev)
{
	(void)e;
	(void)ev;
}

static inline bool eng_tapdance_active(const struct remappr_engine *e)
{
	(void)e;
	return false;
}

static inline bool eng_tapdance_at(const struct remappr_engine *e, uint16_t pos)
{
	(void)e;
	(void)pos;
	return false;
}

static inline uint32_t eng_tapdance_deadline(const struct remappr_engine *e)
{
	(void)e;
	return 0U;
}

static inline bool eng_tapdance_tick(struct remappr_engine *e, uint32_t now)
{
	(void)e;
	(void)now;
	return false;
}

static inline bool eng_leader_active(const struct remappr_engine *e)
{
	(void)e;
	return false;
}

static inline bool eng_leader_at(const struct remappr_engine *e, uint16_t pos)
{
	(void)e;
	(void)pos;
	return false;
}

static inline uint32_t eng_leader_deadline(const struct remappr_engine *e)
{
	(void)e;
	return 0U;
}

static inline bool eng_leader_tick(struct remappr_engine *e, uint32_t now)
{
	(void)e;
	(void)now;
	return false;
}

static inline void eng_sequences_forget(struct remappr_engine *e)
{
	(void)e;
}
#endif /* REMAPPR_BEHAVIOR_HAS_SEQUENCES */

#endif /* REMAPPR_BEHAVIOR_INTERNAL_H_ */
