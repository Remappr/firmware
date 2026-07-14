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
 *   - set_key / set_modifiers mutate the sink's pending state; submit() flushes
 *     one report. The arbiter always calls set_modifiers, then the set_key loop,
 *     then submit — so a report is atomic per flush.
 *   - consumer / sysctrl are full-state (usage on press, 0 on release) and may be
 *     NULL where the transport has no such interface (then the arbiter skips it,
 *     matching the old "no-op" behavior — e.g. BLE has no consumer path yet).
 *   - priority uses enum remappr_transport_class values (higher wins), so the
 *     arbiter's pick order and the §6 election transport score share one ranking.
 *
 * Mouse and other report kinds are added here when the mouse app adopts the sink
 * interface (a later plan phase); keyboard_node carries no pointer interface, so
 * a mouse pointer that is NULL on every current sink is left out for now.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_HID_SINK_H_
#define REMAPPR_HID_SINK_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * One HID output transport (a Strategy). All function pointers except the
 * optional consumer/sysctrl are required. Instances are static (registered once
 * at boot); the arbiter never mutates them.
 */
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

	/** Consumer-page (media) usage, full-state (0 = release). NULL if the
	 *  transport has no consumer interface. */
	int (*consumer)(uint16_t usage);

	/** Generic-Desktop system-control usage, full-state (0 = release). NULL if
	 *  the transport has no system-control interface. */
	int (*sysctrl)(uint16_t usage);
};

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_SINK_H_ */
