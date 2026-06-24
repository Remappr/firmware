/*
 * Remappr keyboard HID report codec — pure, no Zephyr dependency.
 *
 * Holds keyboard state (modifier byte + NKRO bitmap) and serializes it to
 * either a boot 6KRO report or an NKRO bitmap report. Split out from the HID
 * subsystem so the wire layout is unit-testable on native_sim without a USB
 * controller (tests/hid_report).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_HID_REPORT_H_
#define REMAPPR_HID_REPORT_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Highest HID keyboard/keypad usage carried in the NKRO bitmap (0x00..0x77). */
#define REMAPPR_KBD_USAGE_MAX    0x77U
/** NKRO bitmap size: usages 0..0x77 = 120 bits = 15 bytes. */
#define REMAPPR_KBD_BITMAP_BYTES 15U
/** Boot keyboard report: [modifiers][reserved][6 usages]. */
#define REMAPPR_KBD_BOOT_LEN     8U
#define REMAPPR_KBD_BOOT_SLOTS   6U
/** NKRO report: [modifiers][15-byte bitmap]. */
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
 * @param usage   HID keyboard/keypad usage (0x04..0x77). 0 and out-of-range
 *                usages are ignored.
 * @param pressed true on make, false on break.
 */
void remappr_kbd_set_key(struct remappr_kbd_state *state, uint8_t usage,
			 bool pressed);

/** Set the modifier bitmap (HID_KBD_MODIFIER_*). */
void remappr_kbd_set_modifiers(struct remappr_kbd_state *state,
			       uint8_t modifiers);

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
