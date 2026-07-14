/*
 * Remappr host-link built-in transport sinks — the concrete Strategy instances
 * (universal node system plan §4.1/§4.2).
 *
 * USB / BLE / 2.4 GHz radio already expose byte-identical set_key / set_modifiers
 * / submit / ready keyboard APIs (plus consumer where the transport has one), so
 * each sink is just a static remappr_hid_sink binding those existing functions —
 * no wrapper glue. remappr_host_link_register_builtins() registers whichever are
 * compiled into this image. Each block is gated on its transport's Kconfig, so
 * the file is inert on a build with no HID transport (the native_sim contract
 * test registers its own mock sinks instead).
 *
 * The priorities are enum remappr_transport_class values, the SAME ranking the
 * §6 election transport score uses — so the host-link pick order and the election
 * cannot drift apart. The BUILD_ASSERT locks USB > dongle > BLE.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/toolchain.h>

#include <remappr/host_link.h>
#include <remappr/node_election.h> /* enum remappr_transport_class (shared ranking) */

#if defined(CONFIG_REMAPPR_HID)
#include <remappr/hid.h>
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

#if defined(CONFIG_REMAPPR_HID)
static const struct remappr_hid_sink usb_sink = {
	.name = "USB",
	.priority = REMAPPR_XPORT_USB,
	.ready = remappr_hid_ready,
	.set_key = remappr_hid_set_key,
	.set_modifiers = remappr_hid_set_modifiers,
	.submit = remappr_hid_submit,
	.consumer = remappr_hid_consumer,
	.sysctrl = remappr_hid_sysctrl,
};
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
static const struct remappr_hid_sink radio_sink = {
	.name = "2.4 GHz dongle",
	.priority = REMAPPR_XPORT_DONGLE,
	.ready = remappr_radio_ready,
	.set_key = remappr_radio_set_key,
	.set_modifiers = remappr_radio_set_modifiers,
	.submit = remappr_radio_submit,
	.consumer = remappr_radio_input_consumer,
	/* radio system-control is a u8 verb, not the u16 sysctrl signature; the
	 * host system-control key stays USB-only as before (left NULL). */
	.sysctrl = NULL,
};
#endif

#if defined(CONFIG_REMAPPR_BLE)
static const struct remappr_hid_sink ble_sink = {
	.name = "BLE",
	.priority = REMAPPR_XPORT_BLE,
	.ready = remappr_ble_ready,
	.set_key = remappr_ble_set_key,
	.set_modifiers = remappr_ble_set_modifiers,
	.submit = remappr_ble_submit,
	/* BLE HOGP consumer/media report is a later plan phase (N1.5). */
	.consumer = NULL,
	.sysctrl = NULL,
};
#endif

void remappr_host_link_register_builtins(void)
{
#if defined(CONFIG_REMAPPR_HID)
	(void)remappr_host_link_register(&usb_sink);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	(void)remappr_host_link_register(&radio_sink);
#endif
#if defined(CONFIG_REMAPPR_BLE)
	(void)remappr_host_link_register(&ble_sink);
#endif
}
