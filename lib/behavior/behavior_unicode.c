/*
 * Remappr behavior engine — Unicode emitter (§5.2-E).
 *
 * REMAPPR_BH_UNICODE carries a BMP codepoint. There is no HID "type this
 * codepoint" report: every host types Unicode by a keystroke sequence its input
 * method recognises, and the sequence differs per OS. So the emitter builds that
 * sequence as ordinary macro steps and hands it to the SAME player that runs
 * keymap macros — the keys then travel the normal output path (host-link
 * arbiter, node-bus forward, everything), with the player's inter-step timing
 * already tuned for hosts that drop keys sent too fast.
 *
 * The four modes match what the host has to be configured for; none of them can
 * be auto-detected from the device side:
 *
 *   LINUX      IBUS/GTK: Ctrl+Shift+U, hex digits, Enter.
 *   MACOS      "Unicode Hex Input" layout selected: Option held, 4 hex digits.
 *   WINDOWS    Alt held, numpad +, hex digits. Needs the EnableHexNumpad
 *              registry value; without it Windows ignores the sequence.
 *   WINCOMPOSE WinCompose installed: Compose (Right Alt), 'u', hex, Enter.
 *
 * Every mode emits exactly 4 hex digits (zero-padded). macOS REQUIRES the pad;
 * the other three accept leading zeros, so one rule covers all of them.
 *
 * Built with the Unicode family (CONFIG_REMAPPR_BEHAVIOR_UNICODE).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

/* HID usages used by the sequences (Keyboard/Keypad page). */
#define UNI_USAGE_A         0x04U /* 'a'..'f' are contiguous from here */
#define UNI_USAGE_U         0x18U
#define UNI_USAGE_1         0x1EU /* '1'..'9' are contiguous from here */
#define UNI_USAGE_0         0x27U
#define UNI_USAGE_ENTER     0x28U
#define UNI_USAGE_KP_PLUS   0x57U
#define UNI_USAGE_KP_1      0x59U /* keypad '1'..'9' contiguous from here */
#define UNI_USAGE_KP_0      0x62U
#define UNI_USAGE_LCTRL     0xE0U
#define UNI_USAGE_LSHIFT    0xE1U
#define UNI_USAGE_LALT      0xE2U
#define UNI_USAGE_RALT      0xE6U

/* One hex nibble as a main-row usage: 0-9 then a-f. */
static uint16_t uni_hex_usage(uint8_t nibble)
{
	if (nibble == 0U) {
		return UNI_USAGE_0;
	}
	if (nibble < 10U) {
		return (uint16_t)(UNI_USAGE_1 + (nibble - 1U));
	}
	return (uint16_t)(UNI_USAGE_A + (nibble - 10U));
}

/* Same nibble on the KEYPAD, which is what Windows' hex input reads. Only the
 * digits have keypad keys; a-f are typed on the main row there too. */
static uint16_t uni_hex_usage_kp(uint8_t nibble)
{
	if (nibble == 0U) {
		return UNI_USAGE_KP_0;
	}
	if (nibble < 10U) {
		return (uint16_t)(UNI_USAGE_KP_1 + (nibble - 1U));
	}
	return (uint16_t)(UNI_USAGE_A + (nibble - 10U));
}

static uint16_t uni_push(struct remappr_macro_step *steps, uint16_t n,
			 uint8_t op, uint16_t arg)
{
	if (n >= REMAPPR_BEHAVIOR_UNICODE_STEPS) {
		return n; /* the buffer is sized for the longest sequence */
	}
	steps[n] = (struct remappr_macro_step){.op = op, .arg = arg};
	return (uint16_t)(n + 1U);
}

/* Append the codepoint's 4 hex digits, most significant first. */
static uint16_t uni_push_hex(struct remappr_macro_step *steps, uint16_t n,
			     uint16_t cp, bool keypad)
{
	for (int shift = 12; shift >= 0; shift -= 4) {
		uint8_t nibble = (uint8_t)((cp >> shift) & 0xFU);

		n = uni_push(steps, n, REMAPPR_MACRO_TAP,
			     keypad ? uni_hex_usage_kp(nibble)
				    : uni_hex_usage(nibble));
	}
	return n;
}

uint16_t eng_unicode_build(struct remappr_macro_step *steps, uint16_t cp,
			   uint8_t mode)
{
	uint16_t n = 0U;

	switch (mode) {
	case REMAPPR_UNICODE_LINUX:
		/* Ctrl+Shift+U opens the IBUS hex prompt; the modifiers must be
		 * released before the digits or IBUS reads them as chords. */
		n = uni_push(steps, n, REMAPPR_MACRO_PRESS, UNI_USAGE_LCTRL);
		n = uni_push(steps, n, REMAPPR_MACRO_PRESS, UNI_USAGE_LSHIFT);
		n = uni_push(steps, n, REMAPPR_MACRO_TAP, UNI_USAGE_U);
		n = uni_push(steps, n, REMAPPR_MACRO_RELEASE, UNI_USAGE_LSHIFT);
		n = uni_push(steps, n, REMAPPR_MACRO_RELEASE, UNI_USAGE_LCTRL);
		n = uni_push_hex(steps, n, cp, false);
		n = uni_push(steps, n, REMAPPR_MACRO_TAP, UNI_USAGE_ENTER);
		break;
	case REMAPPR_UNICODE_MACOS:
		/* Option stays DOWN across all four digits — that is what the
		 * Unicode Hex Input layout keys off. */
		n = uni_push(steps, n, REMAPPR_MACRO_PRESS, UNI_USAGE_LALT);
		n = uni_push_hex(steps, n, cp, false);
		n = uni_push(steps, n, REMAPPR_MACRO_RELEASE, UNI_USAGE_LALT);
		break;
	case REMAPPR_UNICODE_WINDOWS:
		/* Alt held; the leading keypad '+' is what selects hex entry. */
		n = uni_push(steps, n, REMAPPR_MACRO_PRESS, UNI_USAGE_LALT);
		n = uni_push(steps, n, REMAPPR_MACRO_TAP, UNI_USAGE_KP_PLUS);
		n = uni_push_hex(steps, n, cp, true);
		n = uni_push(steps, n, REMAPPR_MACRO_RELEASE, UNI_USAGE_LALT);
		break;
	case REMAPPR_UNICODE_WINCOMPOSE:
		/* Compose is a TAP, not a held modifier: the sequence that
		 * follows is what WinCompose matches. */
		n = uni_push(steps, n, REMAPPR_MACRO_TAP, UNI_USAGE_RALT);
		n = uni_push(steps, n, REMAPPR_MACRO_TAP, UNI_USAGE_U);
		n = uni_push_hex(steps, n, cp, false);
		n = uni_push(steps, n, REMAPPR_MACRO_TAP, UNI_USAGE_ENTER);
		break;
	default:
		break; /* REMAPPR_UNICODE_NONE, or an unknown mode: emit nothing */
	}

	return n;
}

void eng_unicode_emit(struct remappr_engine *e, uint16_t pos, uint16_t cp)
{
	/* One macro runs at a time: a unicode key pressed while another macro
	 * plays is dropped, not queued. Checked BEFORE building, because the
	 * macro still playing may be the previous codepoint out of uni_steps. */
	if (e->mac.active) {
		return;
	}

	uint16_t n = eng_unicode_build(e->uni_steps, cp, e->unicode_mode);

	if (n == 0U) {
		return;
	}

	/* The player borrows this step list for the whole playback, so it lives
	 * in the engine, not on the stack (same arrangement as a dynamic-macro
	 * slot). */
	e->uni_macro.steps = e->uni_steps;
	e->uni_macro.num_steps = n;
	e->uni_macro.flags = 0U;
	eng_start_macro_direct(e, pos, &e->uni_macro);
}
