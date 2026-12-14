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
 * Security (§19 hardening): every attribute requires an encrypted, bonded link
 * (BT_GATT_PERM_*_ENCRYPT) and ble.c elevates security to L2 on connect, so an
 * unbonded peer cannot write requests or subscribe and a sniffer sees only
 * ciphertext. The channel binds to the FIRST peer that writes it (the control
 * owner); other peers' writes are ignored, and responses + the live input-event
 * stream are notified only to the owner — never broadcast. The firmware also
 * negotiates the ATT MTU on connect (CONFIG_BT_L2CAP_TX_MTU) so a 64-byte frame
 * rides one PDU. The §19 AEAD envelope is the possession-proving leg on top.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BLE_CONTROL_H_
#define REMAPPR_BLE_CONTROL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct bt_conn;

/* Max control/event frame on BLE. Matched to the USB report size so one
 * dispatch path and one set of buffers serve both transports; the host chunks
 * config writes to fit regardless of the negotiated MTU. */
#define REMAPPR_BLE_CONTROL_FRAME_MAX 64

/** Pop one queued request frame into @p req (<= @p cap bytes). Non-blocking.
 *  @return request length (> 0) if one was queued, else 0. */
int remappr_ble_control_poll(uint8_t *req, size_t cap);

/** Notify @p len response bytes to the control owner on the control
 *  characteristic.
 *  @return 0 on success, -ENOTCONN if there is no control owner, or another
 *  negative errno. */
int remappr_ble_control_send(const uint8_t *resp, size_t len);

/** Notify an event frame (tag | @p event_id | u16 len | @p payload) to the
 *  control owner on the event characteristic. Fire-and-forget telemetry; if
 *  there is no owner the event is dropped. @return 0, -ENOTCONN, -EMSGSIZE, or
 *  another negative errno. */
int remappr_ble_control_send_event(uint8_t event_id, const uint8_t *payload,
				   size_t len);

/** Notify a PRE-FRAMED control frame (@p frame, @p len bytes) verbatim on the
 *  event characteristic to the control owner — used for an unsolicited RUCP event
 *  ([0xE2][UCH with the EVENT flag]...) already framed by the control core (no
 *  0xE0 wrapper). Fire-and-forget. @return 0, -ENOTCONN, -EMSGSIZE, or an errno. */
int remappr_ble_control_send_frame(const uint8_t *frame, size_t len);

/** Notify the control transport that @p conn dropped. If it was the control
 *  owner, the channel is released and an auth-session reset is queued (consumed
 *  on the dispatch thread via remappr_ble_control_take_pending_reset()). Call
 *  from the BLE disconnected() callback for every connection. */
void remappr_ble_control_on_disconnect(struct bt_conn *conn);

/** Test-and-clear the pending auth-session reset flag (set when the control
 *  owner disconnects). The dispatch thread calls this and, if true, resets the
 *  §19 auth session — so the session is never torn down off-thread. */
bool remappr_ble_control_take_pending_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BLE_CONTROL_H_ */
