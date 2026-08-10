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

#include "behavior_internal.h"

#include <string.h>

#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
#include <zephyr/kernel.h>
#if defined(CONFIG_CPU_CORTEX_M)
#include <cmsis_core.h>
/* DWT CYCCNT is the CPU-clock cycle counter (e.g. 64 MHz on nRF52840 -> ~15 ns),
 * far finer than k_cycle_get_32's 32 kHz RTC on nRF. */
static inline void prof_cyc_init(void)
{
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CYCCNT = 0U;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}
static inline uint32_t prof_cyc_get(void)
{
	return DWT->CYCCNT;
}
static inline uint32_t prof_cyc_hz(void)
{
	return (uint32_t)SystemCoreClock;
}
#else /* portable fallback (native_sim et al.): the kernel cycle clock */
static inline void prof_cyc_init(void) {}
static inline uint32_t prof_cyc_get(void)
{
	return k_cycle_get_32();
}
static inline uint32_t prof_cyc_hz(void)
{
	return (uint32_t)sys_clock_hw_cycles_per_sec();
}
#endif

uint32_t remappr_engine_profile_hz(void)
{
	return prof_cyc_hz();
}
#endif

/* The eng_* cross-module prototypes and MS_US() live in behavior_internal.h. */

/* ---- output --------------------------------------------------------------
 *
 * The engine keeps a remappr_kbd_state (the NKRO bitmap + a base modifier
 * byte). One-shot (sticky) modifiers are OR'd in at serialize time. Every
 * settled change calls the report callback.
 */

void eng_emit(struct remappr_engine *e)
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
void eng_output_usage(struct remappr_engine *e, uint16_t pos, uint8_t usage)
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
				/* Re-arm the idle timeout on each kept key. */
				if (e->km != NULL &&
				    e->km->caps_word_idle_ms != 0U) {
					e->caps_word_deadline_us =
						e->now_us +
						MS_US(e->km->caps_word_idle_ms);
				}
			} else {
				e->caps_word_active = false;
				e->caps_word_deadline_us = 0U;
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

#if defined(CONFIG_REMAPPR_AUTOCORRECT)
		/* §5.2-E: every emitted key passes through here, which is what
		 * autocorrect needs — it must see the RESOLVED usage (after
		 * layers, tap-hold and morphs), not the raw position. Emitted
		 * last so the key itself is already in the report: the
		 * correction's backspaces then delete a typo the host has
		 * actually seen. */
		eng_autocorrect_on_key(e, pos, (uint8_t)usage);
#endif
	}
	eng_emit(e);
}

/* KEY_REPEAT: replay the last emitted key + the mods active when it fired,
 * held by this position so its release undoes both. No-op until something has
 * been emitted. Does NOT update last_usage/last_mods (so a held repeat key,
 * itself repeated, stays the same key — matching external-firmware). */
void eng_output_repeat(struct remappr_engine *e, uint16_t pos)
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
	eng_emit(e);
}

void eng_release_pos_output(struct remappr_engine *e, uint16_t pos)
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
		eng_layer_pop(e, (uint8_t)ps->pushed_layer);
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

	/* One-shot modifier/key: clear once the key that consumed it releases. */
	if (e->sticky_owner_pos == (int16_t)pos) {
		e->sticky_mods = 0U;
		if (e->sticky_usage != 0U) {
			remappr_kbd_set_key(&e->out, e->sticky_usage, false);
			e->sticky_usage = 0U;
		}
		e->sticky_armed = false;
		e->sticky_owner_pos = -1;
		e->sticky_deadline_us = 0U;
	}
	eng_emit(e);
}

/* ---- layers --------------------------------------------------------------- */

void eng_layer_push(struct remappr_engine *e, uint8_t layer)
{
	if (e->layer_depth < REMAPPR_BEHAVIOR_LAYER_STACK) {
		e->layer_stack[e->layer_depth++] = layer;
	}
}

void eng_layer_pop(struct remappr_engine *e, uint8_t layer)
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
const struct remappr_behavior *
eng_resolve_cell(struct remappr_engine *e, uint16_t pos)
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

/* ---- toggles (§43.6) ------------------------------------------------------
 *
 * Toggle behaviors flip persistent state on each press and ignore the release:
 * TOGGLE_LAYER pushes/pops a layer, KEY_TOGGLE locks a usage down/up. Their
 * output is engine-owned (not position-owned), so it survives the toggling
 * key's release and is cleared on a config flush.
 */

void eng_toggle_layer(struct remappr_engine *e, uint8_t layer)
{
	uint32_t bit = layer < 32U ? (1U << layer) : 0U;

	if (bit != 0U && (e->toggled_layers & bit) != 0U) {
		eng_layer_pop(e, layer);
		e->toggled_layers &= ~bit;
	} else {
		eng_layer_push(e, layer);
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
				eng_emit(e);
				return;
			}
		}
		remappr_kbd_set_key(&e->out, usage, true);
		if (e->toggled_key_count < REMAPPR_BEHAVIOR_MACRO_HELD) {
			e->toggled_keys[e->toggled_key_count++] = usage;
		}
	}
	eng_emit(e);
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
		eng_output_usage(e, pos, ko->replacement);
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

/* Arm the one-shot release-after deadline for a just-armed sticky. A STICKY_*
 * record reuses tapping_term_ms as its own timeout (0 => keymap default; 0 there
 * => never auto-release, i.e. today's consume-on-next-key behavior). */
static void eng_sticky_arm_deadline(struct remappr_engine *e,
				    const struct remappr_behavior *bh)
{
	uint16_t ms = bh->tapping_term_ms != 0U
			      ? bh->tapping_term_ms
			      : (e->km != NULL
					 ? e->km->sticky_release_default_ms
					 : 0U);

	e->sticky_deadline_us = ms != 0U ? e->now_us + MS_US(ms) : 0U;
}

/*
 * Apply one (possibly composite) behavior on a press at `pos`. This is the
 * §43.3 invocation primitive: composite behaviors (mod-morph now; tap-dance /
 * macros later) select a sub-behavior and recurse through here, so every type
 * runs the same pipeline (output ownership, layer push, sticky, tap-hold).
 * `prev_input`/`have_prev` are the input timing captured before this press
 * (for require_prior_idle); they are threaded into recursive sub-invocations.
 */
void eng_apply_behavior(struct remappr_engine *e, uint16_t pos,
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
		eng_consume_sticky_layer(e);
		if (!apply_key_override(e, pos, (uint8_t)bh->tap)) {
			eng_output_usage(e, pos, bh->tap);
		}
		break;
	case REMAPPR_BH_KEY_MODS: {
		/* Hold `hold` mods while `tap` is down (one-slot chord, §5.2-A). Set the
		 * mods first so output_usage's single emit shows mods+key together; both
		 * are owned by this position, so release_pos_output retracts them. */
		uint8_t mods = (uint8_t)bh->hold;

		eng_consume_sticky_layer(e);
		if (mods != 0U) {
			e->held_mods |= mods;
			ps->out_mods = (uint8_t)(ps->out_mods | mods);
			ps->has_output = true;
		}
		eng_output_usage(e, pos, bh->tap);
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
			eng_consume_sticky_layer(e);
			eng_output_usage(e, pos, bh->tap);
			break;
		}
		/* require_prior_idle: typing fast suppresses the hold. */
		if (bh->require_prior_idle_ms != 0U && have_prev &&
		    (ev->time_us - prev_input) < ri) {
			eng_consume_sticky_layer(e);
			eng_output_usage(e, pos, bh->tap);
			break;
		}
		eng_start_pending(e, pos, bh, ev->time_us);
		break;
	}
	case REMAPPR_BH_MOMENTARY:
		eng_layer_push(e, (uint8_t)bh->hold);
		ps->pushed_layer = (int16_t)bh->hold;
		ps->has_output = true;
		break;
	case REMAPPR_BH_TO:
		e->base_layer = (uint8_t)bh->hold;
		break;
	case REMAPPR_BH_STICKY_MOD:
		e->sticky_mods = (uint8_t)(e->sticky_mods | (uint8_t)bh->hold);
		e->sticky_armed = true;
		eng_sticky_arm_deadline(e, bh);
		break;
	case REMAPPR_BH_STICKY_KEY:
		/* One-shot key (§5.2-A): pressed into the report now, released
		 * when the next key that consumes it lifts — sticky-mod
		 * semantics for an arbitrary usage. A modifier usage takes the
		 * sticky-mod path so &sk LSHIFT behaves exactly like &skm. */
		if (REMAPPR_USAGE_IS_MOD((uint8_t)bh->tap)) {
			e->sticky_mods = (uint8_t)(e->sticky_mods |
					 REMAPPR_USAGE_MOD_BIT((uint8_t)bh->tap));
			e->sticky_armed = true;
			eng_sticky_arm_deadline(e, bh);
		} else if ((uint8_t)bh->tap != 0U) {
			e->sticky_usage = (uint8_t)bh->tap;
			remappr_kbd_set_key(&e->out, e->sticky_usage, true);
			e->sticky_armed = true;
			eng_sticky_arm_deadline(e, bh);
			eng_emit(e);
		}
		break;
	case REMAPPR_BH_STICKY_LAYER:
		e->sticky_layer = (int16_t)bh->hold;
		break;
	case REMAPPR_BH_LAYER_MOD: {
		/* Momentary layer + held mods (§5.2-B): push the layer and assert the
		 * mods, both owned by this position so its release pops / clears them. */
		uint8_t mods = (uint8_t)bh->tap;

		eng_layer_push(e, (uint8_t)bh->hold);
		ps->pushed_layer = (int16_t)bh->hold;
		if (mods != 0U) {
			e->held_mods |= mods;
			ps->out_mods = (uint8_t)(ps->out_mods | mods);
		}
		ps->has_output = true;
		eng_emit(e);
		break;
	}
	case REMAPPR_BH_LAYER_TAP_TOGGLE:
		/* Tap-hold: hold past term = momentary layer; tap = toggle it (§5.2-B).
		 * The split runs through the shared tap-hold pending machinery. */
		eng_start_pending(e, pos, bh, ev->time_us);
		break;
	case REMAPPR_BH_LAYER_LOCK:
		/* Pin the current top layer until re-pressed (§5.2-B). */
		eng_toggle_layer(e, active_layer_now(e));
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
		eng_emit(e); /* the GUI mask may change a currently-held report */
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
		/* Type a Unicode codepoint (§5.2-E). The sink callback fires first
		 * as an observer (an app may log it or run its own input method);
		 * then the engine types the configured host sequence, which is a
		 * no-op while the mode is REMAPPR_UNICODE_NONE. */
		eng_consume_sticky_layer(e);
		if (e->unicode_cb != NULL) {
			e->unicode_cb(e->unicode_user, (uint32_t)bh->tap);
		}
		eng_unicode_emit(e, pos, bh->tap);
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
				eng_layer_pop(e, e->auto_layer);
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
		eng_consume_sticky_layer(e);
		e->dyn_macro[slot].steps = e->dyn_steps[slot];
		e->dyn_macro[slot].num_steps = e->dyn_len[slot];
		e->dyn_macro[slot].flags = 0U;
		eng_start_macro_direct(e, pos, &e->dyn_macro[slot]);
		break;
	}
	case REMAPPR_BH_PERIPHERAL:
		/* Forward a peripheral verb to the app's driver sink (§5.2-J). */
		eng_consume_sticky_layer(e);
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
		eng_consume_sticky_layer(e);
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
		eng_consume_sticky_layer(e);
		ps->sysctrl_usage = bh->tap;
		ps->out_sysctrl = true;
		ps->has_output = true;
		if (e->sysctrl_cb != NULL) {
			e->sysctrl_cb(e->sysctrl_user, bh->tap);
		}
		break;
	case REMAPPR_BH_MOD_MORPH: {
		/* `hold` = trigger mod mask; morph iff ALL those mods are held,
		 * or ANY of them with MORPH_ANY_MOD (grave-escape: Shift OR GUI).
		 * sub[0] = unmorphed, sub[1] = morphed (§43.3). */
		uint8_t trig = (uint8_t)bh->hold;
		bool any = (bh->flags & REMAPPR_BHF_MORPH_ANY_MOD) != 0U;
		bool morphed = trig != 0U &&
			       (any ? (e->held_mods & trig) != 0U
				    : (e->held_mods & trig) == trig);
		const struct remappr_behavior *sub =
			remappr_keymap_sub(e->km, bh, morphed ? 1U : 0U);

		if (sub == NULL) {
			break;
		}
		/* Optionally drop mods from the report while morphed (external-firmware-style),
		 * restored when this position releases. A non-zero `tap` is the
		 * explicit suppress mask (external-firmware keep-mods = trigger & ~kept);
		 * tap = 0 suppresses the whole trigger mask (legacy blobs). */
		if (morphed &&
		    (bh->flags & REMAPPR_BHF_MORPH_SUPPRESS_MODS) != 0U) {
			uint8_t sup = (uint8_t)bh->tap;

			if (sup == 0U) {
				sup = trig;
			}
			ps->morph_suppress = sup;
			e->suppress_mods = (uint8_t)(e->suppress_mods | sup);
		}
		eng_apply_behavior(e, pos, sub, ev, prev_input, have_prev);
		break;
	}
	case REMAPPR_BH_TAP_DANCE:
		eng_start_tapdance(e, pos, bh, ev->time_us);
		break;
	case REMAPPR_BH_LEADER:
		/* Open leader capture; the following keys form the sequence. */
		eng_start_leader(e, pos, bh, ev->time_us);
		break;
	case REMAPPR_BH_MACRO:
		eng_consume_sticky_layer(e);
		eng_start_macro(e, pos, bh);
		break;
	case REMAPPR_BH_TOGGLE_LAYER:
		eng_toggle_layer(e, (uint8_t)bh->hold);
		break;
	case REMAPPR_BH_KEY_TOGGLE:
		eng_consume_sticky_layer(e);
		toggle_key(e, (uint8_t)bh->tap);
		break;
	case REMAPPR_BH_KEY_REPEAT:
		eng_consume_sticky_layer(e);
		eng_output_repeat(e, pos);
		break;
	case REMAPPR_BH_ALT_REPEAT: {
		/* Emit the directional opposite of the last emitted key (§5.2-D), with
		 * the mods that were live alongside it, held by this position. */
		uint8_t alt = alt_repeat_of(e->last_usage);
		uint8_t mods = e->last_mods;

		eng_consume_sticky_layer(e);
		if (alt == 0U) {
			break;
		}
		if (mods != 0U) {
			e->held_mods |= mods;
			ps->out_mods = (uint8_t)(ps->out_mods | mods);
			ps->has_output = true;
		}
		eng_output_usage(e, pos, alt);
		break;
	}
	case REMAPPR_BH_CAPS_WORD:
		/* Toggle the modal auto-shift; emits nothing itself. */
		e->caps_word_active = !e->caps_word_active;
		e->caps_word_deadline_us =
			(e->caps_word_active && e->km != NULL &&
			 e->km->caps_word_idle_ms != 0U)
				? e->now_us + MS_US(e->km->caps_word_idle_ms)
				: 0U;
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
		eng_consume_sticky_layer(e);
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

static void on_press(struct remappr_engine *e,
		     const struct remappr_key_event *ev)
{
	const struct remappr_behavior *bh;

	eng_recompute_conditionals(e);
	bh = eng_resolve_cell(e, ev->position);
	struct remappr_pos_state *ps = &e->pos[ev->position];
	uint32_t prev_input = e->last_input_us;
	bool have_prev = e->have_input;

	e->last_input_us = ev->time_us;
	e->have_input = true;
	ps->down = true;

	if (bh == NULL) {
		return;
	}

	eng_apply_behavior(e, ev->position, bh, ev, prev_input, have_prev);
}

void eng_on_release(struct remappr_engine *e,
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

	eng_release_pos_output(e, ev->position);
	eng_macro_pos_released(e, ev->position);
	ps->down = false;
	ps->last_release_us = ev->time_us;

	if (do_retro) {
		/* Salvage a held-alone hold as a tap (§28). */
		eng_output_usage(e, ev->position, retro_usage);
		eng_release_pos_output(e, ev->position);
	}
}

/* Handle an event while a tap-hold decision is pending (capture/resolve). */
static void handle_pending(struct remappr_engine *e,
			   const struct remappr_key_event *ev)
{
	struct remappr_pending *p = &e->pending;

	/* The pending key's own release before a decision => tap. */
	if (ev->position == p->position && !ev->pressed) {
		eng_resolve_as_tap(e, true);
		return;
	}

	/* §28 companion: defer an interrupt-driven hold to the interrupting
	 * key's RELEASE edge instead of its press (so a fast roll taps). */
	bool hold_on_release =
		(p->bh.flags & REMAPPR_BHF_HOLD_TRIGGER_ON_RELEASE) != 0U;

	if (ev->pressed) {
		bool counts = eng_interrupt_counts(p, ev->position);

		if (counts) {
			p->interrupted = true;
			p->interrupt_pos = ev->position;
		}

		switch (p->bh.flavor) {
		case REMAPPR_TH_HOLD_PREFERRED:
		case REMAPPR_TH_TAP_UNLESS_INTR:
			if (counts && !hold_on_release) {
				eng_resolve_as_hold(e);
				eng_process_event(e, ev); /* now no pending */
				return;
			}
			/* hold_on_release: capture and wait for the interrupt
			 * key's release (handled below). */
			eng_capture_event(e, ev);
			return;
		case REMAPPR_TH_BALANCED:
		case REMAPPR_TH_TAP_PREFERRED:
		default:
			/* Wait for the interrupt key's release (balanced) or
			 * the term (both); capture meanwhile. */
			eng_capture_event(e, ev);
			return;
		}
	}

	/* Release of some other key while undecided. Balanced resolves to hold
	 * on the interrupt key's release; HOLD_TRIGGER_ON_RELEASE extends that to
	 * the interrupt-resolving flavors (hold-preferred / tap-unless-intr),
	 * leaving term-only tap-preferred untouched. */
	bool release_resolves =
		(p->bh.flavor == REMAPPR_TH_BALANCED) ||
		(hold_on_release &&
		 (p->bh.flavor == REMAPPR_TH_HOLD_PREFERRED ||
		  p->bh.flavor == REMAPPR_TH_TAP_UNLESS_INTR));

	if (release_resolves && p->interrupted &&
	    ev->position == p->interrupt_pos) {
		eng_resolve_as_hold(e);
		eng_process_event(e, ev);
		return;
	}
	eng_capture_event(e, ev);
}

void eng_process_event(struct remappr_engine *e,
			  const struct remappr_key_event *ev)
{
	e->now_us = ev->time_us;

	if (e->pending.active) {
		handle_pending(e, ev);
		return;
	}

	if (e->td.active) {
		eng_handle_tapdance(e, ev);
		return;
	}

	if (e->leader.active) {
		eng_handle_leader(e, ev);
		return;
	}

	if (eng_combos_try(e, ev)) {
		return;
	}

	if (ev->pressed) {
		e->press_seq++;
		on_press(e, ev);
	} else {
		eng_on_release(e, ev);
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
			e->release_pending_count--;
			return; /* key never actually went up */
		}
		if (pw == 0U) {
			eng_process_event(e, ev);
		} else {
			/* Eager-press is the default; a non-zero press window
			 * would defer here. Treated as eager for simplicity. */
			eng_process_event(e, ev);
		}
	} else {
		uint32_t rw = MS_US(e->km->release_debounce_ms);

		if (rw == 0U) {
			eng_process_event(e, ev);
		} else {
			if (!d->release_pending) {
				e->release_pending_count++;
			}
			d->release_pending = true;
			d->release_deadline_us = ev->time_us + rw;
		}
	}
}

/* Fire any deferred releases that are due at or before `now`. */
static void debounce_tick(struct remappr_engine *e, uint32_t now)
{
	if (e->release_pending_count == 0U) {
		return; /* idle: skip the full POSITIONS_MAX scan (P2) */
	}
	for (uint16_t pos = 0; pos < REMAPPR_BEHAVIOR_POSITIONS_MAX; pos++) {
		struct remappr_debounce *d = &e->deb[pos];

		if (d->release_pending && now >= d->release_deadline_us) {
			struct remappr_key_event rel = {
				.position = pos,
				.pressed = false,
				.time_us = d->release_deadline_us,
			};
			d->release_pending = false;
			e->release_pending_count--;
			eng_process_event(e, &rel);
		}
	}
}

/* ---- timers (tap-hold + combo) ------------------------------------------- */

static void timers_tick(struct remappr_engine *e, uint32_t now)
{
	if (e->combo_capturing && now >= e->combo_deadline_us) {
		eng_combo_flush_all(e);
	}
	if (e->pending.active && now >= e->pending.deadline_us) {
		e->now_us = e->pending.deadline_us;
		if (e->pending.bh.flavor == REMAPPR_TH_TAP_UNLESS_INTR) {
			eng_resolve_as_tap(e, false);
		} else {
			eng_resolve_as_hold(e);
		}
	}
	if (e->td.active && now >= e->td.deadline_us) {
		e->now_us = e->td.deadline_us;
		eng_resolve_tapdance(e);
	}
	if (e->leader.active && now >= e->leader.deadline_us) {
		e->now_us = e->leader.deadline_us;
		eng_leader_cancel(e); /* window lapsed before a sequence completed */
	}
	(void)eng_macro_tick(e, now);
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
#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
	/* Bring up the DWT cycle counter once for the §G3 pump probe. */
	prof_cyc_init();
#endif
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

void remappr_engine_set_unicode_mode(struct remappr_engine *e,
				     enum remappr_unicode_mode mode)
{
	if (e == NULL || mode > REMAPPR_UNICODE_WINCOMPOSE) {
		return; /* an unknown method would type garbage into the host */
	}
	e->unicode_mode = (uint8_t)mode;
}

enum remappr_unicode_mode remappr_engine_unicode_mode(const struct remappr_engine *e)
{
	return (e == NULL) ? REMAPPR_UNICODE_NONE
			   : (enum remappr_unicode_mode)e->unicode_mode;
}

void remappr_engine_set_autocorrect_cb(struct remappr_engine *e,
				       remappr_autocorrect_cb cb, void *user)
{
	e->autocorrect_cb = cb;
	e->autocorrect_user = user;
}

#if defined(CONFIG_REMAPPR_AUTOCORRECT)
void remappr_engine_set_autocorrect_dict(struct remappr_engine *e,
					 const uint8_t *dict, size_t len)
{
	if (e == NULL) {
		return;
	}
	eng_autocorrect_set_dict(e, dict, len);
}

void remappr_engine_set_autocorrect(struct remappr_engine *e, bool enabled)
{
	if (e == NULL) {
		return;
	}
	e->autocorrect_enabled = enabled;
	/* Whatever was typed before the switch is not part of the next word. */
	eng_autocorrect_reset(e);
}
#endif

void remappr_engine_pointer_active(struct remappr_engine *e, uint32_t now_us)
{
	if (!e->auto_layer_on) {
		return;
	}
	if (!e->auto_layer_pushed) {
		eng_layer_push(e, e->auto_layer);
		e->auto_layer_pushed = true;
		eng_emit(e);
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
	eng_force_resolve(e);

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
#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
	uint32_t prof_start = prof_cyc_get();
#endif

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

#ifdef CONFIG_REMAPPR_BEHAVIOR_PROFILE
	/* §G3 probe: cycle cost of this full drain (combo / key-override / layer
	 * resolve run inside debounce_feed), measured with the DWT cycle counter
	 * (Cortex-M) so sub-microsecond pumps are resolved exactly. The counter
	 * wraps, but a single pump is far shorter than its period, so the unsigned
	 * delta is exact. */
	uint32_t prof_cyc = prof_cyc_get() - prof_start;

	e->prof.pump_calls++;
	e->prof.pump_cycles += prof_cyc;
	if (prof_cyc > e->prof.pump_cycles_max) {
		e->prof.pump_cycles_max = prof_cyc;
	}
#endif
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
			eng_combo_flush_all(e);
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
		if (eng_macro_tick(e, now_us)) {
			again = true;
		}
		/* §5.2-B auto mouse-layer: pop once the pointer has been idle. */
		if (e->auto_layer_on && e->auto_layer_pushed &&
		    now_us >= e->auto_layer_deadline_us) {
			eng_layer_pop(e, e->auto_layer);
			e->auto_layer_pushed = false;
			again = true;
		}
		/* Caps-word idle timeout: auto-exit once idle past the deadline
		 * (0 = never). */
		if (e->caps_word_active && e->caps_word_deadline_us != 0U &&
		    now_us >= e->caps_word_deadline_us) {
			e->caps_word_active = false;
			e->caps_word_deadline_us = 0U;
			again = true;
		}
		/* Sticky release-after: an armed one-shot not yet consumed by a
		 * following key auto-releases once past its deadline (0 = never). */
		if (e->sticky_armed && e->sticky_owner_pos < 0 &&
		    e->sticky_deadline_us != 0U &&
		    now_us >= e->sticky_deadline_us) {
			e->sticky_mods = 0U;
			if (e->sticky_usage != 0U) {
				remappr_kbd_set_key(&e->out, e->sticky_usage,
						    false);
				e->sticky_usage = 0U;
			}
			e->sticky_armed = false;
			e->sticky_owner_pos = -1;
			e->sticky_deadline_us = 0U;
			eng_emit(e);
			again = true;
		}
		for (uint16_t pos = 0;
		     e->release_pending_count != 0U &&
		     pos < REMAPPR_BEHAVIOR_POSITIONS_MAX;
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
				e->release_pending_count--;
				eng_process_event(e, &rel);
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

/* Fire an encoder binding's output as one complete tap (apply + immediate
 * release), mirroring leader_fire. Slot POSITIONS_MAX-1 is borrowed as the
 * transient owner position: the tap is synchronous and — guarded by the caller
 * (num_positions < POSITIONS_MAX) — that slot is never a real matrix key, so no
 * state leaks across the borrow. */
static void eng_encoder_fire(struct remappr_engine *e,
			     const struct remappr_behavior *out)
{
	struct remappr_behavior bh = *out; /* copy: apply may re-enter */
	uint16_t pos = REMAPPR_BEHAVIOR_POSITIONS_MAX - 1U;
	struct remappr_key_event ev = {
		.position = pos,
		.pressed = true,
		.time_us = e->now_us,
	};

	eng_apply_behavior(e, pos, &bh, &ev, e->last_input_us, e->have_input);
	eng_release_pos_output(e, pos);
	e->pos[pos].down = false;
}

void remappr_engine_encoder(struct remappr_engine *e, uint8_t encoder_index,
			    enum remappr_encoder_dir dir)
{
	if (e == NULL || e->km == NULL || e->km->encoders == NULL) {
		return;
	}
	/* Borrow slot POSITIONS_MAX-1 as the encoder-tap position; unavailable
	 * only if the matrix already claims every tracked slot. */
	if (e->km->num_positions >= REMAPPR_BEHAVIOR_POSITIONS_MAX) {
		return;
	}

	uint8_t active = active_layer_now(e);
	const struct remappr_encoder *match = NULL;

	/* An exact active-layer binding wins; otherwise the first any-layer one
	 * for this encoder is the fallback (external-firmware per-layer encoder semantics). */
	for (uint8_t i = 0U; i < e->km->num_encoders; i++) {
		const struct remappr_encoder *enc = &e->km->encoders[i];

		if (enc->encoder_index != encoder_index) {
			continue;
		}
		if (enc->layer == active) {
			match = enc;
			break;
		}
		if (enc->layer == REMAPPR_ENCODER_ANY_LAYER && match == NULL) {
			match = enc;
		}
	}
	if (match == NULL) {
		return;
	}

	const struct remappr_behavior *out;

	switch (dir) {
	case REMAPPR_ENCODER_DIR_CW:
		out = &match->cw;
		break;
	case REMAPPR_ENCODER_DIR_CCW:
		out = &match->ccw;
		break;
	case REMAPPR_ENCODER_DIR_PRESS:
		out = &match->press;
		break;
	default:
		return;
	}
	if (out->type == REMAPPR_BH_NONE) {
		return; /* that direction / press is unbound */
	}

	eng_encoder_fire(e, out);
}

void remappr_engine_set_keymap(struct remappr_engine *e,
			       const struct remappr_keymap *km)
{
	/* Config-flush (§19): resolve anything in flight so no decision strands
	 * across the swap. */
	eng_force_resolve(e);
	if (e->combo_capturing) {
		eng_combo_flush_all(e);
	}
	e->td.active = false;
	e->leader.active = false;
	e->leader.len = 0U;
	if (e->mac.active) {
		eng_macro_release_all(e);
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
	e->sticky_deadline_us = 0U;
	e->sticky_layer = -1;
	toggles_clear(e);
	e->caps_word_active = false;
	e->caps_word_deadline_us = 0U;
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
	eng_emit(e); /* settled all-keys-up report */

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
