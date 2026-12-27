/*
 * Remappr host-link built-in transport sinks — the concrete Strategy instances
 * (universal node system plan §4.1/§4.2).
 *
 * USB / BLE / 2.4 GHz radio already expose byte-identical set_key / set_modifiers
 * / submit / ready keyboard APIs (plus consumer where the transport has one, and
 * the optional whole-state set_state fast path where it is implemented), so each
 * sink is just a static remappr_hid_sink binding those existing functions — no
 * wrapper glue. remappr_host_link_register_builtins() registers whichever are
 * compiled into this image. Each block is gated on its transport's Kconfig, so
 * the file is inert on a build with no HID transport (the native_sim contract
 * test registers its own mock sinks instead).
 *
 * The priorities are enum remappr_transport_class values, the SAME ranking the
 * §6 election transport score uses — so the host-link pick order and the election
 * cannot drift apart. The BUILD_ASSERT locks USB > dongle > BLE.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/toolchain.h>

#include <remappr/host_link.h>
#include <remappr/node_election.h> /* enum remappr_transport_class (shared ranking) */

#if defined(CONFIG_REMAPPR_HID) || defined(CONFIG_REMAPPR_HID_AUX)
#include <remappr/hid.h>
#include <remappr/usbd.h> /* remappr_usbd_suspended: the sink's waking() */
#endif
#if defined(CONFIG_REMAPPR_HID_MOUSE)
#include <remappr/hid_mouse.h> /* pointer node's USB output (N7) */
#endif
#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
#include <remappr/hid_gamepad.h> /* joystick node's USB output (plan §7) */
#include <remappr/radio_proto.h>

/* The gamepad op carries the USB report verbatim on every sink. */
BUILD_ASSERT(REMAPPR_JOY_REPORT_LEN == REMAPPR_RADIO_GAMEPAD_PAYLOAD,
	     "the radio gamepad payload is the USB gamepad report");
#endif
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

/* Single source of truth for the arbiter's priority order (plan §4.2). */
BUILD_ASSERT(REMAPPR_XPORT_USB > REMAPPR_XPORT_DONGLE &&
	     REMAPPR_XPORT_DONGLE > REMAPPR_XPORT_BLE,
	     "host-link pick order must match the election transport class ranking");

#if defined(CONFIG_REMAPPR_HID) || defined(CONFIG_REMAPPR_HID_MOUSE) || \
	defined(CONFIG_REMAPPR_HID_GAMEPAD)
#define HAS_USB_SINK 1
static const struct remappr_hid_sink usb_sink = {
	.name = "USB",
	.priority = REMAPPR_XPORT_USB,
#if defined(CONFIG_REMAPPR_HID)
	.ready = remappr_hid_ready,
	.set_key = remappr_hid_set_key,
	.set_modifiers = remappr_hid_set_modifiers,
	.set_state = remappr_hid_set_state,
	.submit = remappr_hid_submit,
	/* ready() stays true while a remote wakeup is pending (usbd.c
	 * remappr_usbd_reachable), so suspended = waking here. */
	.waking = remappr_usbd_suspended,
#elif defined(CONFIG_REMAPPR_HID_MOUSE)
	/* Pointer-only USB node: readiness tracks the mouse interface and the
	 * keyboard triplet stays NULL — the arbiter registers this as a mouse
	 * sink (host_link.c admits a sink with no keyboard ops). */
	.ready = remappr_hid_mouse_ready,
#else
	/* Joystick-only USB node: the same, over the gamepad interface. */
	.ready = remappr_hid_gamepad_ready,
#endif
#if defined(CONFIG_REMAPPR_HID) || defined(CONFIG_REMAPPR_HID_AUX)
	.consumer = remappr_hid_consumer,
	.sysctrl = remappr_hid_sysctrl,
#endif
#if defined(CONFIG_REMAPPR_HID_MOUSE)
	.mouse = remappr_hid_mouse_submit,
#endif
#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
	.gamepad = remappr_hid_gamepad_submit,
#endif
};
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC) && !defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
/* An ESB peer image's device link reaches the other half, not a host: its input
 * goes there only through the cluster uplink (docs/plans/universal-device-model.md §8.4).
 *
 * The 2.4 GHz leg carries a system-control usage as a u8 (§5 REPORT_SYSTEM),
 * while the sink vtable — like the USB interface — is u16. The width is not a
 * real limit: both ends build their System Control report from the SAME
 * descriptor macro (REMAPPR_HID_SYSTEM_REPORT_DESC), whose usage range is
 * 0x81..0x8F, and the dongle widens the byte back to the 16-bit report before
 * submitting it. A usage outside that range cannot be expressed on the wire, so
 * it is refused here rather than silently truncated into a DIFFERENT usage. */
static int radio_sysctrl(uint16_t usage)
{
	if (usage > 0xFFU) {
		return -ENOTSUP;
	}
	return remappr_radio_input_system((uint8_t)usage);
}

static const struct remappr_hid_sink radio_sink = {
	.name = "2.4 GHz dongle",
	.priority = REMAPPR_XPORT_DONGLE,
	.ready = remappr_radio_ready,
	.set_key = remappr_radio_set_key,
	.set_modifiers = remappr_radio_set_modifiers,
	.submit = remappr_radio_submit,
	.consumer = remappr_radio_input_consumer,
	/* Power/sleep/wake over the dongle: the shim above narrows the usage to
	 * the wire's u8. Without it the key died at the wireless boundary even
	 * though the whole path (link REPORT_SYSTEM -> hub HUB_ACT_SYSTEM ->
	 * remappr_dongle_usb_system) already existed on the far side. */
	.sysctrl = radio_sysctrl,
#if defined(CONFIG_REMAPPR_HID_MOUSE)
	/* A pointer node on the 2.4 GHz uplink relays its report through the
	 * dongle's mouse interface — same 7-byte layout, no re-encode. */
	.mouse = remappr_radio_input_mouse,
#endif
#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
	/* Likewise a joystick through the dongle's gamepad interface: the
	 * 17-byte report travels verbatim (input-layout plan §7). */
	.gamepad = remappr_radio_input_gamepad,
#endif
};
#endif

#if defined(CONFIG_REMAPPR_BLE)
static const struct remappr_hid_sink ble_sink = {
	.name = "BLE",
	.priority = REMAPPR_XPORT_BLE,
	.ready = remappr_ble_ready,
	.set_key = remappr_ble_set_key,
	.set_modifiers = remappr_ble_set_modifiers,
	.set_state = remappr_ble_set_state,
	.submit = remappr_ble_submit,
#if defined(CONFIG_REMAPPR_BLE_CONSUMER)
	.consumer = remappr_ble_consumer, /* §N1.5 media over HOGP (opt-in) */
#else
	/* BLE HOGP consumer/media report is opt-in (CONFIG_REMAPPR_BLE_CONSUMER). */
	.consumer = NULL,
#endif
#if defined(CONFIG_REMAPPR_BLE_SYSCTRL)
	.sysctrl = remappr_ble_sysctrl, /* GD System Control over HOGP (opt-in) */
#else
	/* Without the report there is no system-control leg on this transport, so
	 * the key is a no-op here rather than misdirected. */
	.sysctrl = NULL,
#endif
#if defined(CONFIG_REMAPPR_BLE_MOUSE)
	.mouse = remappr_ble_mouse, /* mouse keys / pointer over HOGP */
#endif
};
#endif

void remappr_host_link_register_builtins(void)
{
#if defined(HAS_USB_SINK)
	(void)remappr_host_link_register(&usb_sink);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC) && !defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
	(void)remappr_host_link_register(&radio_sink);
#endif
#if defined(CONFIG_REMAPPR_BLE)
	(void)remappr_host_link_register(&ble_sink);
#endif
}
