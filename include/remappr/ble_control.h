/*
 * Remappr control transport — BLE GATT service (architecture plan §13/§18).
 *
 * The wireless twin of the USB vendor-HID control channel (control_usb.h): a
 * custom GATT service carrying the same transport-agnostic control frames and
 * the same event frames, so the host app speaks one protocol over either link.
 *
 *   Service  52454d50-5200-4354-4c00-000000000001
 *   Control  52454d50-5200-4354-4c00-000000000002  Write + Notify
 *            host writes a request frame; the node notifies the response.
 *   Event    52454d50-5200-4354-4c00-000000000003  Notify
 *            the node pushes unsolicited event frames (live input telemetry).
 *
 * Like the USB binding, the GATT write callback only QUEUES the request (it runs
 * in the Bluetooth RX thread); the application main loop pops it with
 * remappr_ble_control_poll(), dispatches it (so a config COMMIT activates a
 * keymap in the engine's single thread), and replies with
 * remappr_ble_control_send(). Event frames reuse the USB tag/header layout
 * (control_usb.h) so the host decodes one format on every transport.
 *
 * The host must negotiate an ATT MTU >= one frame (>= 67) — the firmware
 * advertises CONFIG_BT_L2CAP_TX_MTU; see the remappr-ble snippet.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_BLE_CONTROL_H_
#define REMAPPR_BLE_CONTROL_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Max control/event frame on BLE. Matched to the USB report size so one
 * dispatch path and one set of buffers serve both transports; the host chunks
 * config writes to fit regardless of the negotiated MTU. */
#define REMAPPR_BLE_CONTROL_FRAME_MAX 64

/** Pop one queued request frame into @p req (<= @p cap bytes). Non-blocking.
 *  @return request length (> 0) if one was queued, else 0. */
int remappr_ble_control_poll(uint8_t *req, size_t cap);

/** Notify @p len response bytes on the control characteristic.
 *  @return 0 on success, -ENOTCONN if no subscriber, or another negative errno. */
int remappr_ble_control_send(const uint8_t *resp, size_t len);

/** Notify an event frame (tag | @p event_id | u16 len | @p payload) on the event
 *  characteristic. Fire-and-forget telemetry. @return 0, -ENOTCONN, -EMSGSIZE,
 *  or another negative errno. */
int remappr_ble_control_send_event(uint8_t event_id, const uint8_t *payload,
				   size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BLE_CONTROL_H_ */
