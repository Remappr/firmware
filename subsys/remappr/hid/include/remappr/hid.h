/*
 * Remappr HID output interface (architecture plan §29).
 *
 * The USB keyboard: a boot 6KRO interface (the fixed 8-byte report a BIOS/UEFI
 * can always parse) plus, where the board declares them, a separate report-
 * protocol NKRO interface and consumer / system-control interfaces, all on the
 * shared Remappr usbd device. A keystroke goes out exactly one keyboard
 * interface (see remappr_hid_set_nkro()).
 *
 * The module owns the keyboard state (modifier byte + NKRO bitmap); the caller
 * (the behavior engine, via the host-link arbiter) sets it and submits. The host
 * LED OUTPUT report is published onto the §5.4 host-state plane.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_H_
#define REMAPPR_HID_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/hid_report.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Highest HID keyboard/keypad usage carried in the NKRO bitmap — the codec's
 * limit, aliased so the two cannot drift. */
#define REMAPPR_HID_USAGE_MAX REMAPPR_KBD_USAGE_MAX

/**
 * Bring up the USB device stack and register the keyboard HID interface.
 *
 * Enables the device immediately on controllers without VBUS detection; on
 * VBUS-aware controllers (the nRF54LM20 HS PHY) enable is deferred to the
 * VBUS-ready message.
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_hid_init(void);

/**
 * Register the consumer and system-control interfaces the board enables, on a
 * device without the keyboard interface (CONFIG_REMAPPR_HID_AUX). It has only
 * remappr_hid_consumer() and remappr_hid_sysctrl() of this module. Call it before
 * remappr_usbd_start().
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_hid_aux_register(void);

/** @return true once the host has selected a configuration and the IN endpoint
 *  is ready to accept reports, and the bus is not suspended
 *  (remappr_usbd_suspended()).
 */
bool remappr_hid_ready(void);

/**
 * Set or clear a key in the keyboard state.
 *
 * @param usage   HID keyboard/keypad usage ID (0x04..0x77). Out-of-range
 *                usages and 0 are ignored.
 * @param pressed true on make, false on break.
 */
void remappr_hid_set_key(uint8_t usage, bool pressed);

/** Set the modifier bitmap (HID_KBD_MODIFIER_*). */
void remappr_hid_set_modifiers(uint8_t modifiers);

/** Replace the whole keyboard state (modifiers + bitmap) in one copy — the
 *  host-link arbiter's fast path instead of a set_key per usage. */
void remappr_hid_set_state(const struct remappr_kbd_state *state);

/**
 * Build a report from the current state and submit it on the IN endpoint,
 * formatted for the host-selected protocol (boot 6KRO or report NKRO).
 *
 * Single-writer: call only from the thread that owns the key state.
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, else negative
 *         errno from the USB stack.
 */
int remappr_hid_submit(void);

/**
 * Enable or disable N-key rollover. 6KRO is the default: keystrokes go out the
 * boot keyboard interface, so a BIOS/UEFI that never issues SET_PROTOCOL(Boot)
 * still types. Enabled (and with the host in report protocol and the board
 * declaring an NKRO interface), keystrokes go out the separate NKRO interface
 * instead; the interface being left is released first. Backs the &nkro /
 * NKRO-toggle system verb (§5.2-I).
 */
void remappr_hid_set_nkro(bool enabled);

/** @return true if N-key rollover is enabled, false in 6KRO mode (the default). */
bool remappr_hid_nkro_enabled(void);

/**
 * Submit a Consumer-page (media-key) usage on the consumer-control interface:
 * the usage on press, 0 on release (full-state, one usage at a time). Backs the
 * &consumer behavior.
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -ENODEV if the
 *         board has no consumer interface (or turned it off), else a USB-stack
 *         errno.
 */
int remappr_hid_consumer(uint16_t usage);

/**
 * Submit a Generic-Desktop System Control usage (power/sleep/wake) on the
 * system-control interface: the usage on press, 0 on release (full-state, one
 * usage at a time). Backs the &syscontrol behavior. Distinct from the on-device
 * device verbs (those never reach the host).
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -ENODEV if the
 *         board has no system-control interface (or turned it off), else a
 *         USB-stack errno.
 */
int remappr_hid_sysctrl(uint16_t usage);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_H_ */
