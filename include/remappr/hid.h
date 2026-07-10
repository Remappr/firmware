/*
 * Remappr HID output interface (architecture plan §29).
 *
 * M1 scope: one USB keyboard interface that is both boot-capable (6KRO, for
 * BIOS) and NKRO in report protocol. The host picks the protocol via
 * SET_PROTOCOL; the report format follows automatically.
 *
 * The interface owns the keyboard state (modifier byte + NKRO bitmap); callers
 * toggle keys and submit. The M2 behavior engine becomes the caller. The IF0/IF1
 * split, consumer/system-control reports, the vendor interface and the
 * host->node LED path land in later milestones.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_HID_H_
#define REMAPPR_HID_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Highest HID keyboard/keypad usage carried in the NKRO bitmap (0x00..0x77). */
#define REMAPPR_HID_USAGE_MAX 0x77U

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

/** @return true once the host has selected a configuration and the IN endpoint
 *  is ready to accept reports.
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
 * Enable or disable N-key rollover. NKRO is the default; when disabled the
 * report path keeps at most 6 simultaneous keys (6KRO-compatibility mode) for
 * hosts that misbehave with full rollover. The HID report format and descriptor
 * are unchanged either way — only the number of concurrent keys is bounded.
 * Backs the &nkro / NKRO-toggle system verb (§5.2-I).
 */
void remappr_hid_set_nkro(bool enabled);

/** @return true if N-key rollover is enabled (the default), false in 6KRO mode. */
bool remappr_hid_nkro_enabled(void);

/**
 * Submit a Consumer-page (media-key) usage on the consumer-control interface:
 * the usage on press, 0 on release (full-state, one usage at a time). Backs the
 * &consumer behavior.
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -ENODEV if the
 *         board declares no consumer interface, else a USB-stack errno.
 */
int remappr_hid_consumer(uint16_t usage);

/**
 * Submit a Generic-Desktop System Control usage (power/sleep/wake) on the
 * system-control interface: the usage on press, 0 on release (full-state, one
 * usage at a time). Backs the &syscontrol behavior. Distinct from the on-device
 * device verbs (those never reach the host).
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -ENODEV if the
 *         board declares no system-control interface, else a USB-stack errno.
 */
int remappr_hid_sysctrl(uint16_t usage);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_H_ */
