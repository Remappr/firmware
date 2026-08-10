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
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_BEHAVIOR_INTERNAL_H_
#define REMAPPR_BEHAVIOR_INTERNAL_H_

#include <remappr/behavior.h>

/* µs helpers — config times are in ms. */
#define MS_US(ms) ((uint32_t)(ms) * 1000U)

/* ---- core (behavior.c): output, layers, dispatch, event pump --------------
 * Defined in behavior.c, called by the feature modules below. */
void eng_emit(struct remappr_engine *e);
void eng_output_usage(struct remappr_engine *e, uint16_t pos, uint8_t usage);
void eng_output_repeat(struct remappr_engine *e, uint16_t pos);
void eng_release_pos_output(struct remappr_engine *e, uint16_t pos);
void eng_layer_push(struct remappr_engine *e, uint8_t layer);
void eng_layer_pop(struct remappr_engine *e, uint8_t layer);
void eng_toggle_layer(struct remappr_engine *e, uint8_t layer);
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

/* ---- tap-hold (behavior_taphold.c) --------------------------------------- */
void eng_consume_sticky_layer(struct remappr_engine *e);
void eng_resolve_as_hold(struct remappr_engine *e);
void eng_resolve_as_tap(struct remappr_engine *e, bool from_release);
void eng_force_resolve(struct remappr_engine *e);
void eng_start_pending(struct remappr_engine *e, uint16_t pos,
		       const struct remappr_behavior *bh, uint32_t now);
bool eng_position_in_list(const uint16_t *list, uint8_t n, uint16_t pos);
bool eng_interrupt_counts(const struct remappr_pending *p, uint16_t pos);
void eng_capture_event(struct remappr_engine *e,
		       const struct remappr_key_event *ev);

/* ---- combos (behavior_combos.c) ------------------------------------------ */
bool eng_combos_try(struct remappr_engine *e,
		    const struct remappr_key_event *ev);
void eng_combo_flush_all(struct remappr_engine *e);

/* ---- macros (behavior_macros.c) ------------------------------------------ */
void eng_macro_release_all(struct remappr_engine *e);
void eng_macro_pos_released(struct remappr_engine *e, uint16_t pos);
void eng_start_macro(struct remappr_engine *e, uint16_t pos,
		     const struct remappr_behavior *bh);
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

void eng_start_macro_direct(struct remappr_engine *e, uint16_t pos,
			    const struct remappr_macro *m);
bool eng_macro_tick(struct remappr_engine *e, uint32_t now);

/* ---- Unicode emitter (behavior_unicode.c) -------------------------------- */
/* Build the per-OS keystroke sequence for @p cp into @p steps (capacity
 * REMAPPR_BEHAVIOR_UNICODE_STEPS); returns the step count, 0 when the mode emits
 * nothing. Split out from the emitter so the sequences are unit-testable without
 * running a whole engine. */
uint16_t eng_unicode_build(struct remappr_macro_step *steps, uint16_t cp,
			   uint8_t mode);
/* Build and play the sequence for @p cp, invoked from @p pos. */
void eng_unicode_emit(struct remappr_engine *e, uint16_t pos, uint16_t cp);

/* ---- conditional layers (behavior_conditionals.c) ------------------------ */
void eng_recompute_conditionals(struct remappr_engine *e);

/* ---- tap-dance + leader sequences (behavior_sequences.c) ----------------- */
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

#endif /* REMAPPR_BEHAVIOR_INTERNAL_H_ */
