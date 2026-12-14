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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/ble_control.h>
#include <remappr/control_inq.h>  /* shared inbound request queue */
#include <remappr/control_usb.h> /* shared event-frame tag/header constants */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/sys/atomic.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_ble, CONFIG_REMAPPR_BLE_LOG_LEVEL);

#define FRAME_MAX REMAPPR_BLE_CONTROL_FRAME_MAX

/* Vendor 128-bit UUIDs (see ble_control.h). The final 48-bit group carries a
 * ULL suffix so it is a 64-bit literal: BT_UUID_128_ENCODE expands it through
 * BT_BYTES_LIST_LE48, which does `(_v) >> 32` / `>> 40`. On a bare (int-sized)
 * small literal that shift is >= the type width and trips
 * -Werror=shift-count-overflow; the encoded UUID bytes are identical either way. */
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x52454d50, 0x5200, 0x4354, 0x4c00, 0x000000000001ULL));
static const struct bt_uuid_128 ctrl_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x52454d50, 0x5200, 0x4354, 0x4c00, 0x000000000002ULL));
static const struct bt_uuid_128 evt_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x52454d50, 0x5200, 0x4354, 0x4c00, 0x000000000003ULL));

/* Inbound request queue (mechanics shared with the USB transport). */
BUILD_ASSERT(FRAME_MAX <= REMAPPR_CTRL_INQ_MSG_MAX);
REMAPPR_CTRL_INQ_DEFINE(ble_reqq);

/*
 * Single active control connection (§19 hardening). The first peer to write the
 * control characteristic owns the control channel; writes from any other
 * connection are ignored, and responses + the live input-event stream are
 * notified ONLY to this connection — never broadcast. ctrl_conn is held with a
 * reference while set, so a main-loop notify cannot race a disconnect into a
 * use-after-free. Claimed/cleared on the Bluetooth RX thread (ctrl_write /
 * remappr_ble_control_on_disconnect); read+reffed under ctrl_lock from the main
 * loop. A dropped owner defers the auth-session reset to the dispatch thread via
 * pending_reset (resetting the PSA session off-thread would race dispatch).
 */
static struct bt_conn *ctrl_conn;
static struct k_spinlock ctrl_lock;
static atomic_t pending_reset;

/* Return a fresh reference to the active control connection, or NULL if none.
 * The caller must bt_conn_unref() it. */
static struct bt_conn *ctrl_conn_ref(void)
{
	k_spinlock_key_t key = k_spin_lock(&ctrl_lock);
	struct bt_conn *c = (ctrl_conn != NULL) ? bt_conn_ref(ctrl_conn) : NULL;

	k_spin_unlock(&ctrl_lock, key);
	return c;
}

static ssize_t ctrl_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  const void *buf, uint16_t len, uint16_t offset,
			  uint8_t flags)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0U) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	/* The ATT MTU allows longer writes than one control frame; refuse them
	 * rather than queue a truncated frame that fails later as ERR_AUTH/ERR_ARG. */
	if (len > REMAPPR_CTRL_INQ_MSG_MAX) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}

	/* Bind the control channel to the first writer; ignore any other peer so a
	 * second connection cannot drive or tear down the owner's session. */
	k_spinlock_key_t key = k_spin_lock(&ctrl_lock);

	if (ctrl_conn == NULL) {
		ctrl_conn = bt_conn_ref(conn);
	}
	bool owner = (ctrl_conn == conn);

	k_spin_unlock(&ctrl_lock, key);

	if (!owner) {
		LOG_DBG("ignoring control write from non-owner connection");
		return len;
	}

	/* BT RX thread: never block. Drop the oldest on overflow (the host waits
	 * on responses, so this is a safety net). */
	if (remappr_ctrl_inq_put(&ble_reqq, buf, len)) {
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
/* Every attribute requires an encrypted (bonded) link: an unbonded peer can
 * neither write requests nor subscribe to responses/telemetry, and a passive
 * sniffer sees only ciphertext. ble.c elevates security to L2 on connect; the
 * §19 AEAD envelope is the second, possession-proving leg on top of this. */
BT_GATT_SERVICE_DEFINE(remappr_ctrl_svc,
	BT_GATT_PRIMARY_SERVICE(&svc_uuid),
	BT_GATT_CHARACTERISTIC(&ctrl_uuid.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP |
				       BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, ctrl_write, NULL),
	BT_GATT_CCC(ctrl_ccc_changed,
		    BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
	BT_GATT_CHARACTERISTIC(&evt_uuid.uuid, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(evt_ccc_changed,
		    BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
);

#define CTRL_VALUE_ATTR (&remappr_ctrl_svc.attrs[2])
#define EVT_VALUE_ATTR  (&remappr_ctrl_svc.attrs[5])

int remappr_ble_control_poll(uint8_t *req, size_t cap)
{
	return remappr_ctrl_inq_poll(&ble_reqq, req, cap);
}

int remappr_ble_control_send(const uint8_t *resp, size_t len)
{
	/* Reply only to the control owner — never broadcast to other subscribers. */
	struct bt_conn *c = ctrl_conn_ref();
	int rc;

	if (c == NULL) {
		return -ENOTCONN;
	}
	rc = bt_gatt_notify(c, CTRL_VALUE_ATTR, resp, len);
	bt_conn_unref(c);
	return rc;
}

int remappr_ble_control_send_event(uint8_t event_id, const uint8_t *payload,
				   size_t len)
{
	uint8_t frame[FRAME_MAX];
	struct bt_conn *c;
	int rc;

	if (len > FRAME_MAX - REMAPPR_CONTROL_USB_EVENT_HDR_LEN) {
		return -EMSGSIZE;
	}

	/* Live input telemetry goes ONLY to the control owner over its encrypted
	 * link — not broadcast — so a co-connected peer cannot harvest keystrokes.
	 * No owner -> no telemetry. */
	c = ctrl_conn_ref();
	if (c == NULL) {
		return -ENOTCONN;
	}

	frame[0] = REMAPPR_CONTROL_USB_EVENT_TAG;
	frame[1] = event_id;
	frame[2] = (uint8_t)(len & 0xFF);
	frame[3] = (uint8_t)(len >> 8);
	memcpy(frame + REMAPPR_CONTROL_USB_EVENT_HDR_LEN, payload, len);

	rc = bt_gatt_notify(c, EVT_VALUE_ATTR, frame,
			    REMAPPR_CONTROL_USB_EVENT_HDR_LEN + len);
	bt_conn_unref(c);
	return rc;
}

int remappr_ble_control_send_frame(const uint8_t *frame, size_t len)
{
	/* Notify a PRE-FRAMED control frame (an unsolicited RUCP [0xE2][UCH EVENT]
	 * event) verbatim on the event characteristic, to the control owner only. */
	struct bt_conn *c = ctrl_conn_ref();
	int rc;

	if (c == NULL) {
		return -ENOTCONN;
	}
	if (len > FRAME_MAX) {
		bt_conn_unref(c);
		return -EMSGSIZE;
	}
	rc = bt_gatt_notify(c, EVT_VALUE_ATTR, frame, len);
	bt_conn_unref(c);
	return rc;
}

void remappr_ble_control_on_disconnect(struct bt_conn *conn)
{
	k_spinlock_key_t key = k_spin_lock(&ctrl_lock);
	bool was_owner = (ctrl_conn != NULL && ctrl_conn == conn);

	if (was_owner) {
		bt_conn_unref(ctrl_conn);
		ctrl_conn = NULL;
	}
	k_spin_unlock(&ctrl_lock, key);

	if (was_owner) {
		/* Tear down the auth session, but on the dispatch thread: resetting
		 * the PSA session here (Bluetooth RX context) would race dispatch. */
		atomic_set(&pending_reset, 1);
		remappr_app_loop_wake();
	}
}

bool remappr_ble_control_take_pending_reset(void)
{
	return atomic_set(&pending_reset, 0) != 0;
}
