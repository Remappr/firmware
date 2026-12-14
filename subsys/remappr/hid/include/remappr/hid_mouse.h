/*
 * Remappr USB HID mouse interface (architecture plan §29, M9). A standalone
 * pointer node's wired output: an 8-button, 16-bit-delta mouse interface
 * (wheel + AC pan) built on the shared Remappr usbd core (usbd.h). The wire
 * payload layout of remappr_radio_mouse_encode() IS the report layout — the
 * same 7-byte report struct fans to USB HID here and to the 2.4 GHz link
 * (radio.h), so the mouse app submits one coalesced report to every transport
 * with no re-encoding (the descriptor is byte-identical to the dongle's mouse
 * interface, so a node-relayed report replays unchanged).
 *
 * Mirrors the keyboard interface (hid.h): set-and-submit, single writer. The
 * accumulation of raw motion/button events into a report is lib/mouse's job
 * (mouse.h); this layer only owns the USB interface and submit.
 *
 * Requires a zephyr,hid-device node labelled hid_mouse and a usb-device
 * controller (zephyr_udc0) in devicetree, so enable it per-board rather than
 * in a shared prj.conf (native_sim has no UDC).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_MOUSE_H_
#define REMAPPR_HID_MOUSE_H_

#include <stdbool.h>

#include <remappr/radio_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Bring up the USB device stack and register the mouse HID interface.
 *
 * Enables the device immediately on controllers without VBUS detection; on
 * VBUS-aware controllers enable is deferred to the VBUS-ready message.
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_hid_mouse_init(void);

/**
 * Register the mouse HID interface WITHOUT bringing up the USB device stack —
 * the composite half of the call above.
 *
 * A keyboard that also has a pointer needs one usbd device carrying both, and
 * the stack must be enabled exactly once AFTER every interface is registered.
 * So the keyboard HID init registers this interface alongside its own and then
 * enables the device; remappr_hid_mouse_init() stays the standalone
 * pointer-node entry point (register + enable) and must not be called on an
 * image that also runs the keyboard HID init.
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_hid_mouse_register(void);

/** @return true once the host has selected a configuration and the IN endpoint
 *  is ready to accept reports, and the bus is not suspended
 *  (remappr_usbd_suspended()) — the submit blocks until the host reads it.
 */
bool remappr_hid_mouse_ready(void);

/**
 * Submit one mouse report. @p m is encoded with remappr_radio_mouse_encode()
 * (its 7-byte payload layout is the report layout) and pushed on the IN
 * endpoint. Single-writer: call only from the thread that owns the report.
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -EINVAL on a
 *         NULL argument, else negative errno from the USB stack.
 */
int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_MOUSE_H_ */
