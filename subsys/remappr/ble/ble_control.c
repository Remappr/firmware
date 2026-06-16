/*
 * Remappr control transport — BLE GATT service (see ble_control.h).
 *
 * A custom primary service with a Write+Notify control characteristic (request
 * in, response out) and a Notify-only event characteristic (telemetry out). The
 * write callback runs in the Bluetooth RX thread, so it only enqueues the
 * request frame; the application main loop dispatches it and notifies the reply.
 * Event frames reuse the USB tag/header layout so the host decodes one format
 * on every transport.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/ble_control.h>
#include <remappr/control_usb.h> /* shared event-frame tag/header constants */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_ble, CONFIG_REMAPPR_BLE_LOG_LEVEL);

#define FRAME_MAX REMAPPR_BLE_CONTROL_FRAME_MAX

/* Vendor 128-bit UUIDs (see ble_control.h). */
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x52454d50, 0x5200, 0x4354, 0x4c00, 0x000000000001));
static const struct bt_uuid_128 ctrl_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x52454d50, 0x5200, 0x4354, 0x4c00, 0x000000000002));
static const struct bt_uuid_128 evt_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x52454d50, 0x5200, 0x4354, 0x4c00, 0x000000000003));

struct ctrl_msg {
	uint8_t len;
	uint8_t data[FRAME_MAX];
};

K_MSGQ_DEFINE(ble_reqq, sizeof(struct ctrl_msg), 4, 4);

static ssize_t ctrl_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  const void *buf, uint16_t len, uint16_t offset,
			  uint8_t flags)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0U) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	struct ctrl_msg msg;
	uint16_t n = len < FRAME_MAX ? len : FRAME_MAX;

	msg.len = (uint8_t)n;
	memcpy(msg.data, buf, n);

	/* BT RX thread: never block. Drop the oldest on overflow (the host waits
	 * on responses, so this is a safety net). */
	if (k_msgq_put(&ble_reqq, &msg, K_NO_WAIT) != 0) {
		struct ctrl_msg discard;

		(void)k_msgq_get(&ble_reqq, &discard, K_NO_WAIT);
		(void)k_msgq_put(&ble_reqq, &msg, K_NO_WAIT);
		LOG_WRN("BLE control request queue overflow; dropped one frame");
	}
	return len;
}

static void ctrl_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_DBG("control notifications %s", value == BT_GATT_CCC_NOTIFY ? "on" : "off");
}

static void evt_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	LOG_DBG("event notifications %s", value == BT_GATT_CCC_NOTIFY ? "on" : "off");
}

/*
 * attrs[]: [0] service, [1] control CHRC decl, [2] control value, [3] control
 * CCC, [4] event CHRC decl, [5] event value, [6] event CCC. Notifications use
 * the value attributes (indices 2 and 5).
 */
BT_GATT_SERVICE_DEFINE(remappr_ctrl_svc,
	BT_GATT_PRIMARY_SERVICE(&svc_uuid),
	BT_GATT_CHARACTERISTIC(&ctrl_uuid.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP |
				       BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_WRITE, NULL, ctrl_write, NULL),
	BT_GATT_CCC(ctrl_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(&evt_uuid.uuid, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(evt_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

#define CTRL_VALUE_ATTR (&remappr_ctrl_svc.attrs[2])
#define EVT_VALUE_ATTR  (&remappr_ctrl_svc.attrs[5])

int remappr_ble_control_poll(uint8_t *req, size_t cap)
{
	struct ctrl_msg msg;

	if (k_msgq_get(&ble_reqq, &msg, K_NO_WAIT) != 0) {
		return 0;
	}

	size_t n = msg.len < cap ? msg.len : cap;

	memcpy(req, msg.data, n);
	return (int)n;
}

int remappr_ble_control_send(const uint8_t *resp, size_t len)
{
	/* conn == NULL notifies every subscribed connection. */
	return bt_gatt_notify(NULL, CTRL_VALUE_ATTR, resp, len);
}

int remappr_ble_control_send_event(uint8_t event_id, const uint8_t *payload,
				   size_t len)
{
	uint8_t frame[FRAME_MAX];

	if (len > FRAME_MAX - REMAPPR_CONTROL_USB_EVENT_HDR_LEN) {
		return -EMSGSIZE;
	}

	frame[0] = REMAPPR_CONTROL_USB_EVENT_TAG;
	frame[1] = event_id;
	frame[2] = (uint8_t)(len & 0xFF);
	frame[3] = (uint8_t)(len >> 8);
	memcpy(frame + REMAPPR_CONTROL_USB_EVENT_HDR_LEN, payload, len);

	return bt_gatt_notify(NULL, EVT_VALUE_ATTR, frame,
			      REMAPPR_CONTROL_USB_EVENT_HDR_LEN + len);
}
