/*
 * Remappr behavior engine — output sink callbacks (split from behavior.h,
 * Phase F). The engine turns key events into HID reports and side-channel
 * verbs (mouse / lighting / consumer / system / ...); each optional sink is a
 * function-pointer typedef registered via the remappr_engine_set_*_cb() API.
 * They live here so a transport/glue TU that only wires sinks can include just
 * this, not the whole engine surface. behavior.h includes this header, so
 * existing <remappr/behavior.h> users are unaffected.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BEHAVIOR_CALLBACKS_H_
#define REMAPPR_BEHAVIOR_CALLBACKS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/behavior_table.h> /* enum remappr_system_action / _mouse_op / ... */
#include <remappr/hid_report.h>     /* struct remappr_kbd_state */

#ifdef __cplusplus
extern "C" {
#endif

/** Report callback: invoked on every settled HID keyboard state change. */
typedef void (*remappr_report_cb)(void *user,
				  const struct remappr_kbd_state *state);

/** System-action callback: invoked when a REMAPPR_BH_SYSTEM behavior fires on
 *  press. The app maps the action to a platform op (reboot / DFU / power-down).
 *  Optional — actions are no-ops until a callback is registered. */
typedef void (*remappr_system_cb)(void *user, enum remappr_system_action action);

/** Mouse callback: invoked with a press (pressed=true) / release (pressed=false)
 *  edge when a REMAPPR_BH_MOUSE behavior fires. The app maps it onto the mouse
 *  driver — button down/up for KEY, start/stop repeating motion for MOVE/SCROLL.
 *  Optional — mouse behaviors are no-ops until a callback is registered. */
typedef void (*remappr_mouse_cb)(void *user, enum remappr_mouse_op op,
				 uint8_t code, bool pressed);

/** Output callback: invoked on press when a REMAPPR_BH_OUTPUT behavior fires.
 *  @p profile is a BLE profile index, or REMAPPR_OUTPUT_NO_PROFILE. The app
 *  maps it onto its connectivity. Optional — no-op until registered. */
typedef void (*remappr_output_cb)(void *user, enum remappr_output_action action,
				  uint8_t profile);

/** Lighting event: the decoded REMAPPR_BH_LIGHTING parameters. hue/sat/val are
 *  meaningful for COLOR (hue 0..360, sat/val 0..100); val alone for SET. */
struct remappr_lighting_event {
	uint8_t  action; /* enum remappr_lighting_action */
	uint8_t  target; /* enum remappr_lighting_target */
	uint16_t hue;
	uint8_t  sat;
	uint8_t  val;
};

/** Lighting callback: invoked on press when a REMAPPR_BH_LIGHTING behavior
 *  fires. The app maps the verb onto the RGB / backlight driver. Optional —
 *  no-op until registered. */
typedef void (*remappr_lighting_cb)(void *user,
				    const struct remappr_lighting_event *ev);

/** Base-layer persist callback: invoked when a REMAPPR_BH_TO_SAVED behavior sets
 *  the base layer, so the app can store it across reboots (§5.2-B). Optional —
 *  the layer still switches without it. */
typedef void (*remappr_base_persist_cb)(void *user, uint8_t base_layer);

/** Unicode callback: invoked on press when a REMAPPR_BH_UNICODE behavior fires,
 *  with the BMP codepoint. An observer (logging, an app-specific input method):
 *  the engine itself types the per-OS sequence selected with
 *  remappr_engine_set_unicode_mode(). Optional — no-op until registered (§5.2-E). */
typedef void (*remappr_unicode_cb)(void *user, uint32_t codepoint);

/** Autocorrect callback: invoked when a REMAPPR_BH_AUTOCORRECT behavior toggles
 *  the on-device autocorrect flag, with the new enabled state. Optional (§5.2-E). */
typedef void (*remappr_autocorrect_cb)(void *user, bool enabled);

/** Peripheral callback: invoked on press when a REMAPPR_BH_PERIPHERAL behavior
 *  fires, with the peripheral kind + the verb's code. The app drives the actual
 *  encoder / haptic / audio / … device. Optional — no-op until set (§5.2-J). */
typedef void (*remappr_peripheral_cb)(void *user,
				      enum remappr_peripheral_kind kind,
				      uint16_t code);

/** Consumer callback: invoked on both edges of a REMAPPR_BH_CONSUMER behavior —
 *  the Consumer-page usage on press, and 0 when the last press releases (full-state,
 *  one usage at a time). The app submits it on the USB/BLE consumer-control
 *  interface. Optional — media keys no-op until a callback is registered. */
typedef void (*remappr_consumer_cb)(void *user, uint16_t usage);

/** System-control callback: invoked on both edges of a REMAPPR_BH_SYS_CTRL
 *  behavior — the Generic-Desktop System Control usage (power/sleep/wake) on
 *  press, and 0 when the last press releases (full-state, one usage at a time).
 *  The app submits it on the USB/BLE system-control interface. Optional — no-op
 *  until set. */
typedef void (*remappr_sysctrl_cb)(void *user, uint16_t usage);

/** Native-control callback: a press at @p position resolved to a transparent
 *  cell at the base layer, so the node runs the input's own (native) control;
 *  the matching release comes with pressed = false. Optional (no-op until set;
 *  CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK). */
typedef void (*remappr_native_cb)(void *user, uint16_t position, bool pressed);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BEHAVIOR_CALLBACKS_H_ */
