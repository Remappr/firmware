/*
 * Remappr downstream host-state plane (architecture plan §5.4). The coordinator
 * floods the host keyboard LED state (Num/Caps/Scroll) and the active-layer mask
 * over the node bus so a follower can light its own Caps-Lock LED or indicate
 * the active layer. State-only, drop-oldest, caps-gated — the same downstream
 * CONTROL-verb idiom as RGB_SYNC (§7). A follower registers a change callback to
 * drive its indicator; the getters expose the latest latched state.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_STATE_H_
#define REMAPPR_HID_STATE_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* HID keyboard-output LED bits (USB HID usage page 0x08 / boot report), the
 * one-byte payload of a REMAPPR_PKT_HID_LED_STATE verb. */
#define REMAPPR_HID_LED_NUM_LOCK    (1u << 0)
#define REMAPPR_HID_LED_CAPS_LOCK   (1u << 1)
#define REMAPPR_HID_LED_SCROLL_LOCK (1u << 2)
#define REMAPPR_HID_LED_COMPOSE     (1u << 3)
#define REMAPPR_HID_LED_KANA        (1u << 4)

/**
 * Notified on a change to the latched host state (either verb). Runs on the
 * node_bus RX context (or the publisher's context) — keep it short (latch or
 * kick a work item), never block.
 */
typedef void (*remappr_hid_state_cb)(void *user);

/** Register the downstream verb handlers (idempotent). @return 0 or negative. */
int remappr_hid_state_init(void);

/**
 * Publish the host LED bitmap. On the coordinator this floods a
 * REMAPPR_PKT_HID_LED_STATE verb downstream and latches it locally; standalone
 * it just latches. A repeat of the current value is suppressed. @return 0 or a
 * negative error.
 */
int remappr_hid_state_publish_leds(uint8_t leds);

/**
 * Publish the active-layer mask (bit N set = layer N active) as a
 * REMAPPR_PKT_LAYER_STATE verb. Same coordinator-floods / standalone-latches
 * rule and change suppression as remappr_hid_state_publish_leds.
 */
int remappr_hid_state_publish_layers(uint32_t layers);

/** Latest host LED bitmap (published locally or received downstream). */
uint8_t remappr_hid_state_leds(void);

/** Latest active-layer mask. */
uint32_t remappr_hid_state_layers(void);

/** Register a single change callback (replaces any prior; NULL clears it). */
void remappr_hid_state_set_cb(remappr_hid_state_cb cb, void *user);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_STATE_H_ */
