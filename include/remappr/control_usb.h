/*
 * Remappr control transport — vendor HID interface (architecture plan §18/§29).
 *
 * A second usbd HID device (vendor usage page 0xFF00) that carries control
 * protocol frames between the host app and the transport-agnostic dispatch core
 * (remappr_control). The host writes a request as a fixed-size HID Output
 * report; the firmware hands it to the application's main loop, which dispatches
 * it and returns the response as a HID Input report. Driverless on every host
 * (hidraw / WebHID), so the Remappr app needs no kernel driver.
 *
 * The transport deliberately does NOT dispatch: config-store COMMIT activates a
 * new keymap via remappr_engine_set_keymap(), which must run in the engine's
 * single thread (the main loop). So the USB callback only enqueues the raw
 * request bytes; the owning loop polls remappr_control_usb_poll(), runs
 * remappr_control_dispatch(), and sends the reply with remappr_control_usb_send().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_CONTROL_USB_H_
#define REMAPPR_CONTROL_USB_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed HID report size for both directions. One control frame fits in a single
 * report; larger payloads (config blobs) ride the protocol's own chunking. */
#define REMAPPR_CONTROL_USB_REPORT_LEN 64

/**
 * Register the vendor-HID control interface (and its request queue). Must be
 * called BEFORE remappr_hid_init() — which initializes and enables the shared
 * usbd device — so the control interface is enumerated alongside the keyboard.
 * Does not touch the usbd device itself.
 *
 * @return 0 on success, negative errno on failure.
 */
int remappr_control_usb_init(void);

/**
 * Pop one pending request frame into @p req (at most @p cap bytes). Non-blocking.
 *
 * @return the request length (> 0) if one was queued, or 0 if none is pending.
 */
int remappr_control_usb_poll(uint8_t *req, size_t cap);

/**
 * Submit @p len response bytes as a HID Input report (zero-padded to the report
 * size). @return 0 on success, -EAGAIN if the host has not configured the
 * interface yet, or another negative errno from the HID stack.
 */
int remappr_control_usb_send(const uint8_t *resp, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_USB_H_ */
