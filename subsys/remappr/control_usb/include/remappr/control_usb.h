/*
 * Remappr control transport — vendor HID interface (architecture plan §18/§29).
 *
 * A second usbd HID device (vendor usage pair 0xFF52:0x52) that carries control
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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

/*
 * Two frame kinds share the IN endpoint, told apart by the leading byte:
 *   - control responses start with the echoed command id (0x01..0x7F);
 *   - unsolicited event frames start with the event tag below.
 * 0xE0 cannot collide with any command id, so the host demuxes on byte 0.
 *
 * Event frame layout (little-endian), zero-padded to the report size:
 *   u8 tag(=0xE0) | u8 event_id | u16 len | payload[len]
 */
#define REMAPPR_CONTROL_USB_EVENT_TAG 0xE0
#define REMAPPR_CONTROL_USB_EVENT_HDR_LEN 4

/** Event ids carried by an event frame. */
enum remappr_control_usb_event_id {
	/* Live input activity: payload is a 6-byte node_proto INPUT_EVENT record
	 * (remappr_input_event_encode), so the same event survives the dongle's
	 * 2.4 GHz relay path unchanged. */
	REMAPPR_CONTROL_USB_EVT_INPUT = 0x01,
};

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
 * Identity provider: encodes this device's identity block into @p out
 * (remappr_identity_encode) and returns its length or a negative errno.
 */
typedef int (*remappr_control_usb_identity_fn)(uint8_t *out, size_t cap);

/**
 * Set what the interface answers to GET_REPORT(Feature): the identity block a
 * host reads to recognise a Remappr device without a VID/PID. Without one the
 * interface answers a block of unknown personality.
 */
void remappr_control_usb_set_identity(remappr_control_usb_identity_fn fn);

/**
 * Pop one pending request frame into @p req (at most @p cap bytes). Non-blocking.
 *
 * @return the request length (> 0) if one was queued, or 0 if none is pending.
 */
int remappr_control_usb_poll(uint8_t *req, size_t cap);

/**
 * Submit @p len response bytes as a HID Input report (zero-padded to the report
 * size) and wait (bounded) for the host to read it, so a §9.2 FRAG chain is paced
 * one frame per host read. @return 0 on success, -EAGAIN if the host has not
 * configured the interface yet, -ETIMEDOUT if the host did not read it in time,
 * -EBUSY while an earlier timed-out reply still owns the (zero-copy) staging
 * buffer, or another negative errno from the HID stack.
 */
int remappr_control_usb_send(const uint8_t *resp, size_t len);

/**
 * Push an unsolicited event frame (tag | @p event_id | len | @p payload) as a
 * HID Input report. Fire-and-forget telemetry: callers ignore the return.
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -EBUSY while the
 *         previous event is still unread (this one is dropped), -EMSGSIZE if the
 *         payload is too large, or another negative errno from the HID stack.
 */
int remappr_control_usb_send_event(uint8_t event_id, const uint8_t *payload,
				   size_t len);

/**
 * Push a PRE-FRAMED control frame (@p frame, @p len bytes) as a HID Input report,
 * verbatim and zero-padded — used for an unsolicited RUCP event ([0xE2][UCH with
 * the EVENT flag]...), which is already fully framed by the control core. Unlike
 * remappr_control_usb_send() this is fire-and-forget (never flow-controlled) and
 * unlike remappr_control_usb_send_event() it adds no 0xE0 wrapper. @return 0,
 * -EAGAIN (interface not ready), -EBUSY (the previous push is still unread; this
 * one is dropped), -EMSGSIZE, or a HID-stack errno.
 */
int remappr_control_usb_send_frame(const uint8_t *frame, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_USB_H_ */
