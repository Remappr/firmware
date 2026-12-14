/*
 * Remappr behavior engine — autocorrect glue (§5.2-E).
 *
 * lib/autocorrect owns the dictionary format and the matcher; this is the part
 * that only the engine can do:
 *
 *   1. turn emitted HID usages into the characters the matcher works on,
 *   2. decide when the typed run is broken (a word boundary, an edit key),
 *   3. play the correction — N backspaces, then the replacement — through the
 *      SAME macro player as keymap macros and the Unicode emitter, so the keys
 *      travel the normal output path (host-link arbiter, node-bus forward) with
 *      the player's inter-step timing already tuned for real hosts.
 *
 * Case is folded for MATCHING (a typo is a typo however it was shifted) but
 * honoured for EMISSION: a replacement byte 'A'-'Z' is typed with a shift press
 * around it. That split is why the usage<->character mapping lives here and not
 * in the pure matcher — it is layout and policy, not dictionary structure.
 *
 * The mapping is deliberately ASCII/US-layout: the dictionary alphabet is bytes,
 * and a non-US host types different characters for the same usages. A layout-
 * aware mapping is a later extension; until then a dictionary authored for a
 * different layout simply never matches, rather than mis-correcting.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

/* Keyboard/Keypad page usages this module reasons about. */
#define AC_USAGE_A         0x04U /* 'a'..'z' contiguous from here */
#define AC_USAGE_Z         0x1DU
#define AC_USAGE_1         0x1EU /* '1'..'9' contiguous, then '0'  */
#define AC_USAGE_9         0x26U
#define AC_USAGE_0         0x27U
#define AC_USAGE_ENTER     0x28U
#define AC_USAGE_ESC       0x29U
#define AC_USAGE_BACKSPACE 0x2AU
#define AC_USAGE_TAB       0x2BU
#define AC_USAGE_SPACE     0x2CU
#define AC_USAGE_MINUS     0x2DU
#define AC_USAGE_APOS      0x34U
#define AC_USAGE_LSHIFT    0xE1U

/*
 * Map an emitted usage to a dictionary character.
 *
 * @return the character, or 0 when this usage is not part of a word — the
 *         caller then breaks the run rather than silently skipping the key,
 *         which would let "te" + Left + "h" masquerade as "teh".
 */
static uint8_t ac_char_of_usage(uint8_t usage)
{
	if (usage >= AC_USAGE_A && usage <= AC_USAGE_Z) {
		return (uint8_t)('a' + (usage - AC_USAGE_A));
	}
	if (usage >= AC_USAGE_1 && usage <= AC_USAGE_9) {
		return (uint8_t)('1' + (usage - AC_USAGE_1));
	}
	if (usage == AC_USAGE_0) {
		return (uint8_t)'0';
	}
	if (usage == AC_USAGE_APOS) {
		return (uint8_t)'\''; /* "dont" -> "don't" needs it inside a word */
	}
	if (usage == AC_USAGE_MINUS) {
		return (uint8_t)'-';
	}
	return 0U;
}

/* The usage for a replacement character, or 0 if it cannot be typed. */
static uint8_t ac_usage_of_char(uint8_t ch, bool *shift)
{
	*shift = false;
	if (ch >= 'a' && ch <= 'z') {
		return (uint8_t)(AC_USAGE_A + (ch - 'a'));
	}
	if (ch >= 'A' && ch <= 'Z') {
		*shift = true;
		return (uint8_t)(AC_USAGE_A + (ch - 'A'));
	}
	if (ch >= '1' && ch <= '9') {
		return (uint8_t)(AC_USAGE_1 + (ch - '1'));
	}
	if (ch == '0') {
		return AC_USAGE_0;
	}
	if (ch == '\'') {
		return AC_USAGE_APOS;
	}
	if (ch == '-') {
		return AC_USAGE_MINUS;
	}
	return 0U;
}

/* Append one step; sets *full instead when the buffer has no room for it. */
static uint16_t ac_push(struct remappr_macro_step *steps, uint16_t n, uint8_t op,
			uint8_t arg, bool *full)
{
	if (n >= REMAPPR_BEHAVIOR_AUTOCORRECT_STEPS) {
		*full = true;
		return n;
	}
	steps[n].op = op;
	steps[n].arg = arg;
	return (uint16_t)(n + 1U);
}

/*
 * Build the correction: delete what was typed, then type the replacement.
 * Returns the step count, or 0 when it does not fit or nothing is typeable —
 * emitting a partial correction would leave the word mangled, so it is all or
 * nothing.
 */
static uint16_t ac_build(struct remappr_macro_step *steps,
			 const struct remappr_autocorrect_match *m)
{
	uint16_t n = 0;
	bool full = false;

	for (uint8_t i = 0; i < m->backspaces; i++) {
		n = ac_push(steps, n, REMAPPR_MACRO_TAP, AC_USAGE_BACKSPACE, &full);
	}

	for (uint8_t i = 0; i < m->repl_len; i++) {
		bool shift = false;
		uint8_t usage = ac_usage_of_char(m->repl[i], &shift);

		if (usage == 0U) {
			return 0U; /* untypeable byte: abandon the whole correction */
		}
		if (shift) {
			n = ac_push(steps, n, REMAPPR_MACRO_PRESS, AC_USAGE_LSHIFT,
				    &full);
			n = ac_push(steps, n, REMAPPR_MACRO_TAP, usage, &full);
			n = ac_push(steps, n, REMAPPR_MACRO_RELEASE, AC_USAGE_LSHIFT,
				    &full);
		} else {
			n = ac_push(steps, n, REMAPPR_MACRO_TAP, usage, &full);
		}
	}

	/* A sequence that did not fit is refused rather than typed truncated (one
	 * that fills the buffer exactly is complete and plays). */
	return full ? 0U : n;
}

void eng_autocorrect_reset(struct remappr_engine *e)
{
	remappr_autocorrect_reset(&e->ac);
}

void eng_autocorrect_set_dict(struct remappr_engine *e, const uint8_t *dict,
			      size_t len)
{
	/* Refuse a dictionary that does not validate: the matcher would still be
	 * bounds-safe, but a structurally broken blob can only produce nonsense
	 * corrections, and silently correcting wrongly is worse than not at all. */
	if (!remappr_autocorrect_validate(dict, len)) {
		remappr_autocorrect_init(&e->ac, NULL, 0U);
		return;
	}
	remappr_autocorrect_init(&e->ac, dict, len);
}

void eng_autocorrect_on_key(struct remappr_engine *e, uint16_t pos, uint8_t usage)
{
	struct remappr_autocorrect_match m;
	uint8_t ch;

	if (!e->autocorrect_enabled) {
		return;
	}

	ch = ac_char_of_usage(usage);
	if (ch == 0U) {
		/* Space, Enter, punctuation, Backspace, a navigation key: the run
		 * of characters before the cursor is no longer contiguous with
		 * what comes next. */
		remappr_autocorrect_reset(&e->ac);
		return;
	}

	if (!remappr_autocorrect_feed(&e->ac, ch, &m)) {
		return;
	}
	/* One macro plays at a time and a correction may still be playing out of
	 * ac_steps: rebuilding it now would rewrite the steps under the player.
	 * The typo stands; restart the history so it does not fire later. */
	if (e->mac.active) {
		remappr_autocorrect_reset(&e->ac);
		return;
	}

	uint16_t n = ac_build(e->ac_steps, &m);

	if (n == 0U) {
		return;
	}

	/* The correction rewrites the characters before the cursor, so the
	 * history no longer describes them — start the next word clean. */
	remappr_autocorrect_reset(&e->ac);

	/* The typo's last key is in the report bitmap but not yet on the wire
	 * (eng_output_usage emits after this hook). Send it on its own, then
	 * release it: otherwise the first backspace rides in the same report (in
	 * an order the host picks), and a replacement letter equal to the still-
	 * held key is no new key-down at all ("teh" would come out "te"). */
	eng_emit(e);
	remappr_kbd_set_key(&e->out, usage, false);
	if (e->pos[pos].out_usage == usage) {
		e->pos[pos].out_usage = 0U;
	}
	eng_emit(e);

	/* The player borrows the step list for the whole playback, so it lives
	 * in the engine (same arrangement as the Unicode emitter). */
	e->ac_macro.steps = e->ac_steps;
	e->ac_macro.num_steps = n;
	e->ac_macro.flags = 0U;
	eng_start_macro_direct(e, pos, &e->ac_macro);
}
