/*
 * Remappr control transport — vendor HID interface (see control_usb.h).
 *
 * Registers a second usbd HID device (vendor usage page 0xFF00) with one 64-byte
 * Output report (host -> device request) and one 64-byte Input report
 * (device -> host response). The OUTPUT callback runs in USB stack context, so
 * it only copies the frame into a message queue; the application main loop pops
 * it with remappr_control_usb_poll(), dispatches it (where COMMIT can safely
 * activate a keymap in the engine's single thread), and replies with
 * remappr_control_usb_send().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/control_usb.h>
#include <remappr/usbd.h>

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/sys/atomic.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

#define REPORT_LEN REMAPPR_CONTROL_USB_REPORT_LEN

/*
 * Vendor-defined HID report descriptor: a single application collection on
 * usage page 0xFF00 with one fixed-length Input report (responses) and one
 * fixed-length Output report (requests), no report ID. Raw item bytes (rather
 * than the HID_* macros) keep the 16-bit vendor usage page unambiguous.
 */
static const uint8_t ctrl_report_desc[] = {
	0x06, 0x00, 0xFF,        /* Usage Page (Vendor-Defined 0xFF00)      */
	0x09, 0x01,              /* Usage (0x01)                            */
	0xA1, 0x01,              /* Collection (Application)                */
	0x09, 0x02,              /*   Usage (0x02) — device->host responses */
	0x15, 0x00,              /*   Logical Minimum (0)                   */
	0x26, 0xFF, 0x00,        /*   Logical Maximum (255)                 */
	0x75, 0x08,              /*   Report Size (8 bits)                  */
	0x95, REPORT_LEN,        /*   Report Count (REPORT_LEN bytes)       */
	0x81, 0x02,              /*   Input (Data,Var,Abs)                  */
	0x09, 0x03,              /*   Usage (0x03) — host->device requests  */
	0x95, REPORT_LEN,        /*   Report Count (REPORT_LEN bytes)       */
	0x91, 0x02,              /*   Output (Data,Var,Abs)                 */
	0xC0,                    /* End Collection                          */
};

/* Staging buffers: USB transfers want a DMA-capable region. Responses and
 * events use separate buffers so an in-flight event never clobbers a response
 * (both are submitted from the main loop, but the transfers complete async). */
UDC_STATIC_BUF_DEFINE(resp_buf, REPORT_LEN);
UDC_STATIC_BUF_DEFINE(evt_buf, REPORT_LEN);

struct ctrl_msg {
	uint8_t len;
	uint8_t data[REPORT_LEN];
};

/* A few in-flight requests is plenty; the host waits for each response anyway. */
K_MSGQ_DEFINE(ctrl_reqq, sizeof(struct ctrl_msg), 4, 4);

static const struct device *ctrl_dev;
static atomic_t iface_ready;

static void ctrl_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("Control HID interface %s", ready ? "ready" : "not ready");
	atomic_set(&iface_ready, ready ? 1 : 0);
}

static int ctrl_get_report(const struct device *dev, const uint8_t type,
			   const uint8_t id, const uint16_t len, uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	return 0;
}

static int ctrl_set_report(const struct device *dev, const uint8_t type,
			   const uint8_t id, const uint16_t len,
			   const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);

	if (type != HID_REPORT_TYPE_OUTPUT || len == 0U) {
		return -ENOTSUP;
	}

	struct ctrl_msg msg;
	uint16_t n = len < REPORT_LEN ? len : REPORT_LEN;

	msg.len = (uint8_t)n;
	memcpy(msg.data, buf, n);

	/* USB context: never block. Drop the oldest if the host outruns the loop
	 * (it serialises on responses, so this is a safety net, not a hot path). */
	if (k_msgq_put(&ctrl_reqq, &msg, K_NO_WAIT) != 0) {
		struct ctrl_msg discard;

		(void)k_msgq_get(&ctrl_reqq, &discard, K_NO_WAIT);
		(void)k_msgq_put(&ctrl_reqq, &msg, K_NO_WAIT);
		LOG_WRN("Control request queue overflow; dropped one frame");
	}
	return 0;
}

static void ctrl_output_report(const struct device *dev, const uint16_t len,
			       const uint8_t *const buf)
{
	(void)ctrl_set_report(dev, HID_REPORT_TYPE_OUTPUT, 0U, len, buf);
}

/* Providing this (even as a no-op) makes hid_device_submit_report() asynchronous:
 * without it the USB-HID core blocks on k_sem_take(K_FOREVER) until the host
 * reads the IN endpoint. Nothing on the host drains the live-event endpoint, so
 * a blocking send would freeze the caller (the main loop) on the first event.
 * The event stream is lossy by design, so completion needs no action here. */
static void ctrl_input_report_done(const struct device *dev,
				   const uint8_t *const report)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(report);
}

static struct hid_device_ops ctrl_ops = {
	.iface_ready = ctrl_iface_ready,
	.get_report = ctrl_get_report,
	.set_report = ctrl_set_report,
	.input_report_done = ctrl_input_report_done,
	.output_report = ctrl_output_report,
};

int remappr_control_usb_init(void)
{
	int err;

	ctrl_dev = DEVICE_DT_GET(DT_NODELABEL(hid_ctrl));
	if (!device_is_ready(ctrl_dev)) {
		LOG_ERR("Control HID device not ready");
		return -ENODEV;
	}

	err = hid_device_register(ctrl_dev, ctrl_report_desc,
				  sizeof(ctrl_report_desc), &ctrl_ops);
	if (err) {
		LOG_ERR("Failed to register control HID device (%d)", err);
		return err;
	}

	LOG_INF("Control HID interface registered (vendor 0xFF00)");
	return 0;
}

int remappr_control_usb_poll(uint8_t *req, size_t cap)
{
	struct ctrl_msg msg;

	if (k_msgq_get(&ctrl_reqq, &msg, K_NO_WAIT) != 0) {
		return 0;
	}

	size_t n = msg.len < cap ? msg.len : cap;

	memcpy(req, msg.data, n);
	return (int)n;
}

int remappr_control_usb_send(const uint8_t *resp, size_t len)
{
	if (atomic_get(&iface_ready) == 0) {
		return -EAGAIN;
	}
	if (len > REPORT_LEN) {
		len = REPORT_LEN;
	}

	/* HID input reports are fixed size: copy + zero-pad to the report length. */
	memcpy(resp_buf, resp, len);
	memset(resp_buf + len, 0, REPORT_LEN - len);

	return hid_device_submit_report(ctrl_dev, REPORT_LEN, resp_buf);
}

int remappr_control_usb_send_event(uint8_t event_id, const uint8_t *payload,
				   size_t len)
{
	if (len > REPORT_LEN - REMAPPR_CONTROL_USB_EVENT_HDR_LEN) {
		return -EMSGSIZE;
	}
	if (atomic_get(&iface_ready) == 0) {
		return -EAGAIN;
	}

	evt_buf[0] = REMAPPR_CONTROL_USB_EVENT_TAG;
	evt_buf[1] = event_id;
	evt_buf[2] = (uint8_t)(len & 0xFF);
	evt_buf[3] = (uint8_t)(len >> 8);
	memcpy(evt_buf + REMAPPR_CONTROL_USB_EVENT_HDR_LEN, payload, len);
	memset(evt_buf + REMAPPR_CONTROL_USB_EVENT_HDR_LEN + len, 0,
	       REPORT_LEN - REMAPPR_CONTROL_USB_EVENT_HDR_LEN - len);

	/* Fire-and-forget: if the endpoint is still busy the event is dropped
	 * (telemetry is lossy by design, matching node_proto INPUT_EVENT). */
	return hid_device_submit_report(ctrl_dev, REPORT_LEN, evt_buf);
}
