/*
 * Remappr keyboard HID report codec — pure, no Zephyr dependency.
 *
 * Holds keyboard state (modifier byte + NKRO bitmap) and serializes it to
 * either a boot 6KRO report or an NKRO bitmap report. Split out from the HID
 * subsystem so the wire layout is unit-testable on native_sim without a USB
 * controller (tests/hid_report).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_REPORT_H_
#define REMAPPR_HID_REPORT_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Highest HID keyboard/keypad usage carried in the NKRO bitmap (0x00..0xA7):
 *  through keypad comma (0x85), International1-9 (0x87..0x8F: Ro, Kana, Yen,
 *  Henkan, Muhenkan, ...), LANG1-9 (0x90..0x98: Hangul/Hanja, ...) and the
 *  keyboard-page Mute/Volume (0x7F..0x81). 0xA5..0xA7 are reserved usages,
 *  kept so the bitmap is whole bytes. */
#define REMAPPR_KBD_USAGE_MAX    0xA7U
/** The usages the 2.4 GHz KBD_STATE report has always carried (0x00..0x77);
 *  the rest ride the KBD_EXT report (radio_proto.h). */
#define REMAPPR_KBD_BASE_USAGE_MAX 0x77U
/** HID modifier keys occupy usages 0xE0..0xE7; usage 0xE0+n is modifier-byte
 *  bit n (LeftCtrl..RightGUI) per the HID Usage Tables. They live above the
 *  bitmap range, so they ride the wire as ordinary usages and fold into the
 *  modifier byte via remappr_kbd_set_modifier_key. */
#define REMAPPR_KBD_MODIFIER_USAGE_MIN 0xE0U
#define REMAPPR_KBD_MODIFIER_USAGE_MAX 0xE7U
/** NKRO bitmap size: usages 0..0xA7 = 168 bits = 21 bytes. */
#define REMAPPR_KBD_BITMAP_BYTES 21U
/** The first REMAPPR_KBD_BASE_BITMAP_BYTES (usages 0..0x77) are the 2.4 GHz
 *  KBD_STATE bitmap; the remaining REMAPPR_KBD_EXT_BITMAP_BYTES (0x78..0xA7)
 *  are the KBD_EXT payload. */
#define REMAPPR_KBD_BASE_BITMAP_BYTES 15U
#define REMAPPR_KBD_EXT_BITMAP_BYTES  (REMAPPR_KBD_BITMAP_BYTES - REMAPPR_KBD_BASE_BITMAP_BYTES)
/** Boot keyboard report: [modifiers][reserved][6 usages]. */
#define REMAPPR_KBD_BOOT_LEN     8U
#define REMAPPR_KBD_BOOT_SLOTS   6U
/** NKRO report: [modifiers][21-byte bitmap]. */
#define REMAPPR_KBD_NKRO_LEN     (1U + REMAPPR_KBD_BITMAP_BYTES)

/** Keyboard state. Treat as opaque; mutate via the helpers below. */
struct remappr_kbd_state {
	uint8_t modifiers;
	uint8_t bitmap[REMAPPR_KBD_BITMAP_BYTES];
};

/** Clear all keys and modifiers. */
void remappr_kbd_reset(struct remappr_kbd_state *state);

/**
 * Set or clear one key.
 *
 * @param usage   HID keyboard/keypad usage (0x04..0xA7). 0 and out-of-range
 *                usages are ignored.
 * @param pressed true on make, false on break.
 */
void remappr_kbd_set_key(struct remappr_kbd_state *state, uint8_t usage,
			 bool pressed);

/** Set the modifier bitmap (HID_KBD_MODIFIER_*). */
void remappr_kbd_set_modifiers(struct remappr_kbd_state *state,
			       uint8_t modifiers);

/**
 * Apply a single modifier *usage* (0xE0..0xE7) to the modifier byte: usage
 * 0xE0+n sets or clears modifier bit n. Lets a caller drive modifiers through
 * the same per-usage interface as keys — e.g. a follower forwarding held
 * modifiers upstream as ordinary INPUT_KEY usages over the node bus.
 *
 * @return true if @p usage was a modifier usage and was applied; false if it is
 *         outside 0xE0..0xE7, in which case the caller should fall back to
 *         remappr_kbd_set_key for ordinary keys.
 */
bool remappr_kbd_set_modifier_key(struct remappr_kbd_state *state,
				  uint8_t usage, bool pressed);

/**
 * Serialize the boot 6KRO report into @p out (>= REMAPPR_KBD_BOOT_LEN bytes).
 * If more than 6 keys are held, all six key slots are set to 0x01
 * (ErrorRollOver) per the HID boot spec.
 *
 * @return number of bytes written (REMAPPR_KBD_BOOT_LEN).
 */
size_t remappr_kbd_build_boot(const struct remappr_kbd_state *state,
			      uint8_t *out);

/**
 * Serialize the NKRO report into @p out (>= REMAPPR_KBD_NKRO_LEN bytes):
 * modifier byte followed by the key bitmap.
 *
 * @return number of bytes written (REMAPPR_KBD_NKRO_LEN).
 */
size_t remappr_kbd_build_nkro(const struct remappr_kbd_state *state,
			      uint8_t *out);

/**
 * Serialize the NKRO report, but keep at most @p max_keys held usages (lowest
 * usage codes first); any beyond the limit are dropped from the bitmap. The
 * report format is unchanged — only the number of simultaneous keys is bounded.
 * @p max_keys == 0 means no limit (identical to remappr_kbd_build_nkro).
 *
 * Backs the runtime "6KRO compatibility" mode (REMAPPR_KBD_BOOT_SLOTS) for
 * hosts that misbehave with full N-key rollover while still negotiating the
 * report protocol. Modifiers are always reported in full.
 *
 * @return number of bytes written (REMAPPR_KBD_NKRO_LEN).
 */
size_t remappr_kbd_build_nkro_limited(const struct remappr_kbd_state *state,
				      uint8_t *out, unsigned int max_keys);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_REPORT_H_ */
