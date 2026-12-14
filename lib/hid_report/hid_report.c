/*
 * Remappr keyboard HID report codec — pure C (see lib/hid_report/include/remappr/hid_report.h).
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/hid_report.h>

#include <string.h>

#define BIT_OF(usage) ((uint8_t)(1U << ((usage) & 0x07U)))
#define BYTE_OF(usage) ((usage) >> 3U)

void remappr_kbd_reset(struct remappr_kbd_state *state)
{
	state->modifiers = 0U;
	memset(state->bitmap, 0, sizeof(state->bitmap));
}

void remappr_kbd_set_key(struct remappr_kbd_state *state, uint8_t usage,
			 bool pressed)
{
	if (usage == 0U || usage > REMAPPR_KBD_USAGE_MAX) {
		return;
	}

	if (pressed) {
		state->bitmap[BYTE_OF(usage)] |= BIT_OF(usage);
	} else {
		state->bitmap[BYTE_OF(usage)] &= (uint8_t)~BIT_OF(usage);
	}
}

void remappr_kbd_set_modifiers(struct remappr_kbd_state *state,
			       uint8_t modifiers)
{
	state->modifiers = modifiers;
}

bool remappr_kbd_set_modifier_key(struct remappr_kbd_state *state,
				  uint8_t usage, bool pressed)
{
	if (usage < REMAPPR_KBD_MODIFIER_USAGE_MIN ||
	    usage > REMAPPR_KBD_MODIFIER_USAGE_MAX) {
		return false;
	}

	uint8_t mask = (uint8_t)(1U << (usage - REMAPPR_KBD_MODIFIER_USAGE_MIN));

	if (pressed) {
		state->modifiers |= mask;
	} else {
		state->modifiers &= (uint8_t)~mask;
	}
	return true;
}

size_t remappr_kbd_build_boot(const struct remappr_kbd_state *state,
			      uint8_t *out)
{
	uint8_t slot = 0U;

	memset(out, 0, REMAPPR_KBD_BOOT_LEN);
	out[0] = state->modifiers;

	for (uint16_t usage = 1U; usage <= REMAPPR_KBD_USAGE_MAX; usage++) {
		if (state->bitmap[BYTE_OF(usage)] & BIT_OF(usage)) {
			if (slot >= REMAPPR_KBD_BOOT_SLOTS) {
				/* Too many keys for boot 6KRO: ErrorRollOver. */
				memset(&out[2], 0x01, REMAPPR_KBD_BOOT_SLOTS);
				break;
			}
			out[2U + slot++] = (uint8_t)usage;
		}
	}

	return REMAPPR_KBD_BOOT_LEN;
}

size_t remappr_kbd_build_nkro(const struct remappr_kbd_state *state,
			      uint8_t *out)
{
	out[0] = state->modifiers;
	memcpy(&out[1], state->bitmap, REMAPPR_KBD_BITMAP_BYTES);

	return REMAPPR_KBD_NKRO_LEN;
}

size_t remappr_kbd_build_nkro_limited(const struct remappr_kbd_state *state,
				      uint8_t *out, unsigned int max_keys)
{
	if (max_keys == 0U) {
		return remappr_kbd_build_nkro(state, out);
	}

	out[0] = state->modifiers;
	memset(&out[1], 0, REMAPPR_KBD_BITMAP_BYTES);

	unsigned int kept = 0U;

	for (uint16_t usage = 1U;
	     usage <= REMAPPR_KBD_USAGE_MAX && kept < max_keys; usage++) {
		if (state->bitmap[BYTE_OF(usage)] & BIT_OF(usage)) {
			out[1U + BYTE_OF(usage)] |= BIT_OF(usage);
			kept++;
		}
	}

	return REMAPPR_KBD_NKRO_LEN;
}
