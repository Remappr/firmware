/*
 * Remappr control transport — vendor HID interface (see control_usb.h).
 *
 * Registers a second usbd HID device (vendor usage pair 0xFF52:0x52) with one
 * 64-byte Output report (host -> device request), one 64-byte Input report
 * (device -> host response) and one Feature report, the identity block a host
 * reads to recognise the device without a VID/PID. The OUTPUT callback runs in USB stack context, so
 * it only copies the frame into a message queue; the application main loop pops
 * it with remappr_control_usb_poll(), dispatches it (where COMMIT can safely
 * activate a keymap in the engine's single thread), and replies with
 * remappr_control_usb_send().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_inq.h>
#include <remappr/control_usb.h>
#include <remappr/identity.h>
#include <remappr/usbd.h>

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/sys/atomic.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

#define REPORT_LEN REMAPPR_CONTROL_USB_REPORT_LEN

#define ID_LEN REMAPPR_IDENTITY_MAX_LEN
BUILD_ASSERT(ID_LEN <= 255U, "identity Feature report count is one byte");

/*
 * Vendor-defined HID report descriptor: a single application collection on the
 * Remappr usage pair with one fixed-length Input report (responses), one
 * fixed-length Output report (requests) and one Feature report (identity), no
 * report ID — HID would then require one on every report, changing every frame.
 * Raw item bytes (rather than the HID_* macros) keep the 16-bit vendor usage
 * page unambiguous.
 */
static const uint8_t ctrl_report_desc[] = {
	0x06, (uint8_t)REMAPPR_WIRE_CTRL_USAGE_PAGE,
	(uint8_t)(REMAPPR_WIRE_CTRL_USAGE_PAGE >> 8), /* Usage Page (Remappr)    */
	0x09, REMAPPR_WIRE_CTRL_USAGE,                /* Usage (Remappr control) */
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
	0x09, 0x04,              /*   Usage (0x04) — identity block         */
	0x95, ID_LEN,            /*   Report Count (ID_LEN bytes)           */
	0xB1, 0x02,              /*   Feature (Data,Var,Abs)                */
	0xC0,                    /* End Collection                          */
};

/* Staging buffers: USB transfers want a DMA-capable region. Responses and
 * events use separate buffers so an in-flight event never clobbers a response
 * (both are submitted from the main loop, but the transfers complete async). */
UDC_STATIC_BUF_DEFINE(resp_buf, REPORT_LEN);
UDC_STATIC_BUF_DEFINE(evt_buf, REPORT_LEN);
/* Own buffer for a pre-framed push (an unsolicited RUCP [0xE2][UCH EVENT] frame),
 * so it never clobbers an in-flight response or 0xE0 telemetry event. */
UDC_STATIC_BUF_DEFINE(frame_buf, REPORT_LEN);

/* Inbound request queue (mechanics shared with the BLE transport). */
BUILD_ASSERT(REPORT_LEN <= REMAPPR_CTRL_INQ_MSG_MAX);
REMAPPR_CTRL_INQ_DEFINE(ctrl_reqq);

static const struct device *ctrl_dev;
static atomic_t iface_ready;
static remappr_control_usb_identity_fn identity_fn;

/* Response send is FLOW-CONTROLLED: hid_device_submit_report() is async (a no-op
 * input_report_done keeps it from blocking the loop on the lossy EVENT endpoint),
 * so a §9.2 FRAG chain of responses would submit frame N+1 while the host has not
 * yet read frame N — the endpoint's net_buf is still in flight and the submit
 * fails -ENOMEM, losing every fragment but the first. This semaphore makes ONLY
 * the response path wait for its completion (the host is actively reading a reply
 * it asked for, so the wait is a host-read latency, ~sub-ms), pacing the chain one
 * frame per read. Events stay fire-and-forget (they never take this sem). */
static K_SEM_DEFINE(resp_done_sem, 0, 1);
#define CTRL_RESP_DONE_TIMEOUT_MS 250

/* usbd_hid submits zero-copy: the endpoint reads the staging buffer itself when
 * the host polls, so a buffer must not be rewritten until its transfer completes
 * (ctrl_input_report_done, which also runs when a transfer is cancelled). One
 * flag per buffer; a send that finds its buffer still in flight returns -EBUSY
 * instead of overwriting bytes the host has not read yet. */
static atomic_t resp_inflight;
static atomic_t evt_inflight;
static atomic_t frame_inflight;

static void ctrl_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("Control HID interface %s", ready ? "ready" : "not ready");
	atomic_set(&iface_ready, ready ? 1 : 0);
}

/* GET_REPORT(Feature): the identity block, zero-padded to the declared size. A
 * transport with no provider still answers as a Remappr device of unknown
 * personality, so hosts can always find it. */
static int ctrl_get_report(const struct device *dev, const uint8_t type,
			   const uint8_t id, const uint16_t len, uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);

	if (type != HID_REPORT_TYPE_FEATURE) {
		return 0;
	}

	/* Static: up to 255 B, and the USB thread (its only caller) has a small
	 * stack that identity_fn's own locals also use. */
	static uint8_t block[ID_LEN];
	int n;

	if (identity_fn != NULL) {
		n = identity_fn(block, sizeof(block));
	} else {
		const struct remappr_identity none = {0};

		n = remappr_identity_encode(&none, block, sizeof(block));
	}
	if (n < 0) {
		LOG_WRN("Identity encode failed (%d)", n);
		return n;
	}

	const size_t out = MIN((size_t)len, sizeof(block));

	memset(&block[n], 0, sizeof(block) - (size_t)n);
	memcpy(buf, block, out);
	return (int)out;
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

	/* USB context: never block. Drop the oldest if the host outruns the loop
	 * (it serialises on responses, so this is a safety net, not a hot path). */
	if (remappr_ctrl_inq_put(&ctrl_reqq, buf, len)) {
		LOG_WRN("Control request queue overflow; dropped one frame");
	}
	return 0;
}

static void ctrl_output_report(const struct device *dev, const uint16_t len,
			       const uint8_t *const buf)
{
	(void)ctrl_set_report(dev, HID_REPORT_TYPE_OUTPUT, 0U, len, buf);
}

/* Providing this makes hid_device_submit_report() asynchronous: without it the
 * USB-HID core blocks on k_sem_take(K_FOREVER) until the host reads the IN
 * endpoint. Nothing on the host drains the live-event endpoint, so a blocking
 * send would freeze the caller (the main loop) on the first event. */
static void ctrl_input_report_done(const struct device *dev,
				   const uint8_t *const report)
{
	ARG_UNUSED(dev);
	/* Wake a response send waiting for the host to consume this report (frees the
	 * net_buf so the next FRAG frame can submit). ONLY the response buffer signals,
	 * so the lossy event path never blocks a send. Give BEFORE clearing the flag:
	 * the next send can only claim the buffer after the clear, and its
	 * k_sem_reset() then swallows this give instead of an early wake-up. */
	if (report == resp_buf) {
		k_sem_give(&resp_done_sem);
		atomic_clear(&resp_inflight);
	} else if (report == evt_buf) {
		atomic_clear(&evt_inflight);
	} else if (report == frame_buf) {
		atomic_clear(&frame_inflight);
	}
}

/* Copy @p len bytes into the claimed staging @p buf (zero-padded to the fixed
 * report length) and submit it; releases the claim if the submit fails. */
static int submit_staged(uint8_t *buf, atomic_t *inflight, const uint8_t *src,
			 size_t len)
{
	memcpy(buf, src, len);
	memset(buf + len, 0, REPORT_LEN - len);

	int rc = hid_device_submit_report(ctrl_dev, REPORT_LEN, buf);

	if (rc != 0) {
		atomic_clear(inflight);
	}
	return rc;
}

static const struct hid_device_ops ctrl_ops = {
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

	LOG_INF("Control HID interface registered (vendor 0x%04X:0x%02X)",
		REMAPPR_WIRE_CTRL_USAGE_PAGE, REMAPPR_WIRE_CTRL_USAGE);
	return 0;
}

void remappr_control_usb_set_identity(remappr_control_usb_identity_fn fn)
{
	identity_fn = fn;
}

int remappr_control_usb_poll(uint8_t *req, size_t cap)
{
	return remappr_ctrl_inq_poll(&ctrl_reqq, req, cap);
}

int remappr_control_usb_send(const uint8_t *resp, size_t len)
{
	if (atomic_get(&iface_ready) == 0) {
		return -EAGAIN;
	}
	if (len > REPORT_LEN) {
		len = REPORT_LEN;
	}
	/* A previous reply the host never read (its send timed out) still owns the
	 * buffer; overwriting it would hand the host this reply twice and let the
	 * stale completion pace the wrong frame. */
	if (!atomic_cas(&resp_inflight, 0, 1)) {
		return -EBUSY;
	}

	/* Clear any stale completion, submit, then wait for the host to read this
	 * report before returning — so remappr_control_frag_send() sends the next
	 * fragment only once this one is off the endpoint (§9.2 chain pacing). The
	 * host is reading a reply it requested, so this is a short read-latency wait;
	 * a host that abandoned the read hits the timeout and the chain aborts cleanly. */
	k_sem_reset(&resp_done_sem);

	int rc = submit_staged(resp_buf, &resp_inflight, resp, len);

	if (rc) {
		return rc;
	}
	if (k_sem_take(&resp_done_sem, K_MSEC(CTRL_RESP_DONE_TIMEOUT_MS)) != 0) {
		return -ETIMEDOUT;
	}
	return 0;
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
	/* Fire-and-forget: while the previous event is still unread the new one is
	 * dropped (telemetry is lossy by design, matching node_proto INPUT_EVENT) —
	 * which also keeps a host that never opens the interface from exhausting the
	 * endpoint's buffer pool on every keypress. */
	if (!atomic_cas(&evt_inflight, 0, 1)) {
		return -EBUSY;
	}

	evt_buf[0] = REMAPPR_CONTROL_USB_EVENT_TAG;
	evt_buf[1] = event_id;
	evt_buf[2] = (uint8_t)(len & 0xFF);
	evt_buf[3] = (uint8_t)(len >> 8);
	memcpy(evt_buf + REMAPPR_CONTROL_USB_EVENT_HDR_LEN, payload, len);
	memset(evt_buf + REMAPPR_CONTROL_USB_EVENT_HDR_LEN + len, 0,
	       REPORT_LEN - REMAPPR_CONTROL_USB_EVENT_HDR_LEN - len);

	int rc = hid_device_submit_report(ctrl_dev, REPORT_LEN, evt_buf);

	if (rc != 0) {
		atomic_clear(&evt_inflight);
	}
	return rc;
}

int remappr_control_usb_send_frame(const uint8_t *frame, size_t len)
{
	if (atomic_get(&iface_ready) == 0) {
		return -EAGAIN;
	}
	if (len > REPORT_LEN) {
		return -EMSGSIZE;
	}

	/* Push a pre-framed control frame (e.g. an unsolicited RUCP [0xE2][UCH EVENT]
	 * event) verbatim on the shared IN endpoint — no 0xE0 wrapper (that is
	 * send_event) and never flow-controlled (that is the resp_buf reply path). Own
	 * buffer, fire-and-forget: dropped while the previous push is still unread. */
	if (!atomic_cas(&frame_inflight, 0, 1)) {
		return -EBUSY;
	}
	return submit_staged(frame_buf, &frame_inflight, frame, len);
}
