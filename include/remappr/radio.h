/*
 * Remappr 2.4 GHz device output — the radio_link service (plan §13/§15, M7.4).
 *
 * Zephyr glue that drives the pure device link core (radio_link.h): a service
 * thread runs the core's wakeup/service loop against a radio backend (§13 —
 * in-process ESB on single-chip tiers, the SPI coprocessor on split tiers),
 * persists the bond over settings, and exposes the same keyboard output API
 * as hid.h / ble.h (set_key / set_modifiers / submit / ready) so the
 * keyboard_node engine sink fans a settled report to every transport without
 * caring which one is up.
 *
 * native_sim has no radio, so this subsystem is board-enabled only; the
 * decision core underneath is unit-tested on native_sim against the real
 * dongle hub.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_RADIO_H_
#define REMAPPR_RADIO_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Bring up the radio link: load the stored bond, start the backend and the
 * service thread. With CONFIG_REMAPPR_RADIO_AUTOPAIR an unbonded device
 * arms pairing immediately (the dongle's button still gates the window).
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_radio_init(void);

/** @return true while the link is up (session established — input flows). */
bool remappr_radio_ready(void);

/** Arm/disarm pairing on an unbonded device (overrides AUTOPAIR policy). */
int remappr_radio_pair(bool arm);

/** Set or clear a key in the keyboard state (usage 0x04..0x77). */
void remappr_radio_set_key(uint8_t usage, bool pressed);

/** Set the modifier bitmap (HID_KBD_MODIFIER_*). */
void remappr_radio_set_modifiers(uint8_t modifiers);

/**
 * Hand the current keyboard state to the link (full-state NKRO frame; the
 * §15 k-repeat policy and slot timing happen on the service thread).
 * @return 0, or -EAGAIN while the link is down (state is kept either way —
 * the link pushes the latest state when it comes up).
 */
int remappr_radio_submit(void);

/**
 * Hand a fully-built NKRO frame straight to the link, bypassing the local
 * set_key/build accumulation. For the split-tier radio coprocessor, which
 * receives the already-settled 16-byte NKRO state from the main MCU over the
 * SPI link (§14) and injects it into its local link core.
 * @return 0, or -EAGAIN while the link is down (state is kept either way).
 */
int remappr_radio_submit_nkro(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD]);

/** Queue a mouse delta frame (mouse personalities). */
int remappr_radio_input_mouse(const struct remappr_radio_mouse *m);

/** Queue a consumer-control usage (full-state, 0 = release). */
int remappr_radio_input_consumer(uint16_t usage);

/** Queue a system-control usage (full-state, 0 = release). */
int remappr_radio_input_system(uint8_t usage);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RADIO_H_ */
