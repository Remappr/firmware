/*
 * Remappr HID output sink — one interface, every transport (universal node
 * system plan §4.1).
 *
 * USB (hid.h), BLE HOGP (ble.h) and the 2.4 GHz radio link (radio.h) each expose
 * a byte-identical set_key / set_modifiers / submit / ready keyboard API, plus an
 * optional consumer/system-control transport. Historically the keyboard_node
 * engine hand-repeated the same "for usage 1..MAX { set_key }" fan-out loop once
 * per transport in three places. This vtable is the Strategy interface that
 * collapses that: each transport registers ONE remappr_hid_sink and the host-link
 * arbiter (host_link.h) drives exactly one of them by priority.
 *
 * Contract (normative):
 *   - Every op is non-blocking and callable from the report thread. A sink must
 *     not sleep or take a lock shared with an ISR/RX thread on this path.
 *   - set_key / set_modifiers (or the optional set_state) mutate the sink's
 *     pending state; submit() flushes one report. The arbiter always sets the
 *     whole state (set_state, else set_modifiers then the set_key loop), then
 *     calls submit — so a report is atomic per flush.
 *   - consumer / sysctrl are full-state (usage on press, 0 on release) and may be
 *     NULL where the transport has no such interface (then the arbiter skips it,
 *     matching the old "no-op" behavior — e.g. BLE without the opt-in
 *     REMAPPR_BLE_CONSUMER / REMAPPR_BLE_SYSCTRL reports).
 *   - priority uses enum remappr_transport_class values (higher wins), so the
 *     arbiter's pick order and the §6 election transport score share one ranking.
 *
 * The pointer (mouse) report is the optional `mouse` op (plan §4.1/N7): the mouse
 * app registers a sink whose keyboard triplet is NULL and whose `mouse` carries
 * the coalesced pointer report, so a standalone pointer node's output rides the
 * same USB -> 2.4 GHz -> BLE arbitration. Keyboard-only nodes leave it NULL, the
 * same way BLE leaves consumer/sysctrl NULL.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_SINK_H_
#define REMAPPR_HID_SINK_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Full pointer report (radio_proto.h) and keyboard state (hid_report.h) —
 * declared, not included: the vtable only takes pointers to them, keeping this
 * header free of any transport dependency. */
struct remappr_radio_mouse;
struct remappr_kbd_state;

/**
 * One HID output transport (a Strategy). ready() is required, plus the keyboard
 * triplet (set_key / set_modifiers / submit) and/or mouse and/or gamepad;
 * set_state, consumer and sysctrl are optional. Instances are static (registered once at boot); the
 * arbiter never mutates them.
 */
/** The cluster uplink's priority (docs/plans/universal-device-model.md §5.4): above
 *  every transport class (enum remappr_transport_class tops out at USB = 3), so
 *  a coordinated follower types through its coordinator while the uplink is
 *  ready, and falls through to its own links when it is not. */
#define REMAPPR_HID_SINK_PRIO_CLUSTER_UPLINK 4U

struct remappr_hid_sink {
	/** Stable, human-readable name for logs ("USB", "2.4 GHz dongle", "BLE"). */
	const char *name;

	/** Selection priority — enum remappr_transport_class, higher wins. The
	 *  arbiter owns the class->priority ranking; the sink only declares its
	 *  class here so pick order and the election score cannot drift apart. */
	uint8_t priority;

	/** @return true when this transport can accept a report right now (host
	 *  configured / peer subscribed / session live). */
	bool (*ready)(void);

	/** Set or clear one HID keyboard usage (0x04..REMAPPR_HID_USAGE_MAX) in the
	 *  pending report. Out-of-range usages and 0 are ignored by the sink. */
	void (*set_key)(uint8_t usage, bool pressed);

	/** Set the modifier bitmap (HID_KBD_MODIFIER_*) in the pending report. */
	void (*set_modifiers)(uint8_t modifiers);

	/** Flush the pending report. @return 0, -EAGAIN if not ready, else errno. */
	int (*submit)(void);

	/** Optional: @return true while this transport's host sleeps and a wakeup
	 *  it asked for is still pending (USB remote wakeup). A refused report is
	 *  then owed here, not a stall: the arbiter neither cools the link nor
	 *  falls through, so the key wakes the host and types on it, never on a
	 *  fallback host. NULL = the transport never waits for a wakeup. */
	bool (*waking)(void);

	/** Optional fast path: replace the whole pending keyboard state (modifiers +
	 *  bitmap) in one copy. When set, the arbiter calls it instead of
	 *  set_modifiers + a set_key per usage; NULL keeps that loop. The state it
	 *  passes never carries usage 0 (the loop never did either). */
	void (*set_state)(const struct remappr_kbd_state *state);

	/** Consumer-page (media) usage, full-state (0 = release). NULL if the
	 *  transport has no consumer interface. */
	int (*consumer)(uint16_t usage);

	/** Generic-Desktop system-control usage, full-state (0 = release). NULL if
	 *  the transport has no system-control interface. */
	int (*sysctrl)(uint16_t usage);

	/** Full-state pointer report — buttons + X/Y deltas + wheel/pan. NULL on
	 *  every keyboard-only sink (the arbiter then skips it, matching the old
	 *  no-op fan-out). A pointer node's sink provides this and leaves the
	 *  keyboard triplet NULL; remappr_host_link_mouse() routes here. */
	int (*mouse)(const struct remappr_radio_mouse *report);

	/** Full-state gamepad report: the joystick's 17-byte USB report
	 *  (REMAPPR_RADIO_GAMEPAD_PAYLOAD, remappr_joy_report_encode()), passed
	 *  verbatim. NULL on every sink without a gamepad transport. A joystick
	 *  node's sink provides this and leaves the keyboard triplet NULL;
	 *  remappr_host_link_gamepad() routes here. */
	int (*gamepad)(const uint8_t *report);

	/** Keys held at a switch to or from this sink stay out of the new link's
	 *  keyboard reports until they are released and pressed again (the
	 *  cluster uplink, docs/plans/universal-device-model.md §5.4: both paths usually
	 *  end at the same host, so a held key must not type twice). false: the new
	 *  link gets the held keys at once (USB -> dongle fallback). */
	bool isolated;
};

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_SINK_H_ */
