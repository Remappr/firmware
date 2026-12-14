/*
 * Remappr BLE HOGP keyboard output + multi-host profile glue (plan §13, M6.2).
 *
 * This is the Zephyr/NCS Bluetooth host glue that drives the pure profile-slot
 * manager (profile_slots.h). The manager decides *what* to do — switch active
 * slot, advertise directed/pairable, drop a link, delete a bond — and emits an
 * action bitmask; this glue performs those actions against the Bluetooth stack
 * and maps each slot to its own bt_id identity (one bond per slot). Keyboard
 * input is delivered over HID-over-GATT (NCS BT_HIDS) as the standard 8-byte
 * boot keyboard report, built by the shared hid_report codec so the USB and BLE
 * outputs are byte-identical.
 *
 * The output API mirrors hid.h (set_key / set_modifiers / submit / ready) so the
 * keyboard_node engine sink can fan a settled report to both transports without
 * caring which one is up. native_sim has no BLE controller, so this whole
 * subsystem is build-only there; it links and runs on a radio-capable board.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BLE_H_
#define REMAPPR_BLE_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/hid_report.h> /* struct remappr_kbd_state (set_state) */

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_profile_mgr;

/**
 * Bring up the Bluetooth host: enable the stack, load bonds, create one
 * identity per profile slot, register the HID-over-GATT service, initialise the
 * profile-slot manager from stored bonds, and start advertising for the active
 * slot (directed reconnect if it is bonded, open pairing if it is empty).
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_ble_init(void);

/** @return true once a peer is connected on the active slot and has enabled
 *  notifications on at least one input report. Each report is then sent only
 *  if the peer enabled that one: a send on a report it did not subscribe to
 *  returns -EAGAIN. */
bool remappr_ble_ready(void);

/**
 * Push a battery state-of-charge to the BLE Battery Service (BAS), so a
 * direct-BLE host sees the node's charge (P2). Called by the app's battery
 * poller from a remappr_battery_read() result.
 *
 * @param soc_percent 0..100. An unknown reading (0xFF / >100) is rejected and
 *                    leaves the last reported level unchanged.
 * @return 0 on success, -EAGAIN before init, -EINVAL for an out-of-range value.
 */
int remappr_ble_set_battery(uint8_t soc_percent);

/**
 * Set or clear a key in the keyboard state.
 *
 * @param usage   HID keyboard/keypad usage ID (0x04..0xA7). 0 and out-of-range
 *                usages are ignored.
 * @param pressed true on make, false on break.
 */
void remappr_ble_set_key(uint8_t usage, bool pressed);

/** Set the modifier bitmap (HID_KBD_MODIFIER_*). */
void remappr_ble_set_modifiers(uint8_t modifiers);

/** Replace the whole pending keyboard state (modifiers + bitmap) in one copy —
 *  the host-link arbiter's fast path instead of a set_key per usage. */
void remappr_ble_set_state(const struct remappr_kbd_state *state);

/**
 * Build the boot keyboard report from the current state and notify it to the
 * connected peer on the active slot.
 *
 * @return 0 on success, -EAGAIN if no peer is ready, else negative errno from
 *         the host stack.
 */
int remappr_ble_submit(void);

#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
/**
 * Send a Consumer-page (media) usage over HOGP, full-state (0 = release), §N1.5.
 * Requires CONFIG_REMAPPR_BLE_CONSUMER (adds the consumer report + HID report
 * IDs; a host bonded before that was enabled must re-pair). @return 0, -EAGAIN
 * if no peer is ready, else negative errno from the host stack.
 */
int remappr_ble_consumer(uint16_t usage);
#endif

#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
/**
 * Send a Generic-Desktop System Control usage (power/sleep/wake) over HOGP,
 * full-state (0 = release). Requires CONFIG_REMAPPR_BLE_SYSCTRL, which adds the
 * report + HID report IDs to the map, so a host bonded before it was enabled
 * must re-pair. @return 0, -EAGAIN if no peer is ready, else negative errno from
 * the host stack.
 */
int remappr_ble_sysctrl(uint16_t usage);
#endif

#if defined(CONFIG_REMAPPR_BLE_MOUSE)
struct remappr_radio_mouse;
/**
 * Send a mouse report (buttons, X/Y, wheel, pan) over HOGP — the same fields as
 * the USB and 2.4 GHz mouse reports. Requires CONFIG_REMAPPR_BLE_MOUSE, which
 * adds the report + HID report IDs to the map, so a host bonded before it was
 * enabled must re-pair once. @return 0, -EAGAIN if no peer is ready, else
 * negative errno.
 */
int remappr_ble_mouse(const struct remappr_radio_mouse *m);
#endif

/* ---- profile control ----------------------------------------------------- *
 * These drive the manager and queue the resulting action bitmask for the host
 * stack: the Bluetooth host calls run on one system-workqueue item, so these
 * return without waiting on an HCI round-trip and never interleave with the BT
 * RX thread's re-advertise. Used by the control protocol
 * (remappr_control_set_profiles) and the local profile-switch bindings.
 */

/** The profile-slot manager owned by the glue, for remappr_control_set_profiles
 *  (NULL before remappr_ble_init). */
struct remappr_profile_mgr *remappr_ble_profiles(void);

/**
 * Control-protocol action sink: queues a manager-emitted action bitmask for the
 * Bluetooth stack (applied on the system workqueue, merged with any action still
 * pending). Matches remappr_control_profile_action_fn so it can be passed
 * straight to remappr_control_set_profiles(); @p user is ignored.
 */
void remappr_ble_apply_action(void *user, uint32_t action);

/** Switch the active host to slot @p idx and apply the result. Returns 0, or
 *  -EINVAL if the glue is not initialised / @p idx is out of range. */
int remappr_ble_select_profile(uint8_t idx);

/** Switch to the next / previous host slot (wrapping) and apply the result. */
int remappr_ble_next_profile(void);
int remappr_ble_prev_profile(void);

/** Clear (unbond) slot @p idx and apply the result. Returns 0 or -EINVAL. */
int remappr_ble_clear_profile(uint8_t idx);

/**
 * Host link mode (link speed plan S6): @p fast asks the host for a 7.5 ms
 * interval with peripheral latency 0; otherwise the build's battery values
 * (CONFIG_BT_PERIPHERAL_PREF_*). Requested once each host link is encrypted
 * and, on a change, at once on the live link. A host may refuse (Apple hosts
 * refuse intervals under 15 ms): the link then keeps its parameters.
 */
void remappr_ble_set_host_fast(bool fast);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BLE_H_ */
