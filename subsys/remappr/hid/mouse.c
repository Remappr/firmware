/*
 * Remappr HID mouse interface — standalone pointer node wired output (§29, M9).
 *
 * One mouse HID interface (8 buttons, 16-bit X/Y deltas, wheel + AC pan) over
 * the shared Remappr usbd core. The report descriptor is byte-identical to the
 * dongle's mouse interface, and the report bytes ARE remappr_radio_mouse_encode()'s
 * 7-byte payload — so the coalesced report from lib/mouse fans here and to the
 * 2.4 GHz link unchanged. See include/remappr/hid_mouse.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/usbd.h>

#include <remappr/hid_mouse.h>
#include <remappr/hid_report_desc.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/usb/class/hid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

/* Mouse: [buttons u8 | dx i16 | dy i16 | wheel i8 | pan i8] = 7 bytes,
 * matching the §15 radio mouse payload field-for-field (and the dongle's mouse
 * descriptor — a relayed report replays unchanged). */
static const uint8_t mouse_report_desc[] = {REMAPPR_HID_MOUSE_REPORT_DESC};

UDC_STATIC_BUF_DEFINE(report_buf, REMAPPR_RADIO_MOUSE_PAYLOAD);

static const struct device *hid_dev;
static struct usbd_context *usbd_ctx;
static atomic_t iface_ready;

static void mouse_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("HID mouse interface %s", ready ? "ready" : "not ready");
	atomic_set(&iface_ready, ready ? 1 : 0);
}

static int mouse_get_report(const struct device *dev, const uint8_t type,
			    const uint8_t id, const uint16_t len,
			    uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	return 0;
}

static int mouse_set_report(const struct device *dev, const uint8_t type,
			    const uint8_t id, const uint16_t len,
			    const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	/* The mouse interface has no OUTPUT report. */
	return type == HID_REPORT_TYPE_OUTPUT ? -ENOTSUP : 0;
}

static void mouse_set_idle(const struct device *dev, const uint8_t id,
			   const uint32_t duration)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(duration);
}

static uint32_t mouse_get_idle(const struct device *dev, const uint8_t id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	return 0;
}

static void mouse_set_protocol(const struct device *dev, const uint8_t proto)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(proto);
}

static void mouse_output_report(const struct device *dev, const uint16_t len,
				const uint8_t *const buf)
{
	(void)mouse_set_report(dev, HID_REPORT_TYPE_OUTPUT, 0U, len, buf);
}

static struct hid_device_ops mouse_ops = {
	.iface_ready = mouse_iface_ready,
	.get_report = mouse_get_report,
	.set_report = mouse_set_report,
	.set_idle = mouse_set_idle,
	.get_idle = mouse_get_idle,
	.set_protocol = mouse_set_protocol,
	.output_report = mouse_output_report,
};

static void usbd_msg_cb(struct usbd_context *const ctx,
			const struct usbd_msg *const msg)
{
	LOG_DBG("USBD message: %s", usbd_msg_type_string(msg->type));

	if (!usbd_can_detect_vbus(ctx)) {
		return;
	}

	if (msg->type == USBD_MSG_VBUS_READY) {
		if (usbd_enable(ctx)) {
			LOG_ERR("Failed to enable device on VBUS ready");
		}
	} else if (msg->type == USBD_MSG_VBUS_REMOVED) {
		if (usbd_disable(ctx)) {
			LOG_ERR("Failed to disable device on VBUS removed");
		}
	}
}

bool remappr_hid_mouse_ready(void)
{
	return atomic_get(&iface_ready) != 0;
}

int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m)
{
	if (m == NULL) {
		return -EINVAL;
	}
	if (!remappr_hid_mouse_ready()) {
		return -EAGAIN;
	}

	/* The radio payload layout doubles as the report layout. */
	if (remappr_radio_mouse_encode(m, report_buf) != REMAPPR_RP_OK) {
		return -EINVAL;
	}

	return hid_device_submit_report(hid_dev, REMAPPR_RADIO_MOUSE_PAYLOAD,
					report_buf);
}

int remappr_hid_mouse_register(void)
{
	int err;

	hid_dev = DEVICE_DT_GET(DT_NODELABEL(hid_mouse));
	if (!device_is_ready(hid_dev)) {
		LOG_ERR("HID mouse device not ready");
		return -ENODEV;
	}

	err = hid_device_register(hid_dev, mouse_report_desc,
				  sizeof(mouse_report_desc), &mouse_ops);
	if (err) {
		LOG_ERR("Failed to register HID mouse device (%d)", err);
		return err;
	}
	return 0;
}

int remappr_hid_mouse_init(void)
{
	int err = remappr_hid_mouse_register();

	if (err) {
		return err;
	}

	usbd_ctx = remappr_usbd_init_device(usbd_msg_cb);
	if (usbd_ctx == NULL) {
		return -ENODEV;
	}

	if (!usbd_can_detect_vbus(usbd_ctx)) {
		err = usbd_enable(usbd_ctx);
		if (err) {
			LOG_ERR("Failed to enable USB device (%d)", err);
			return err;
		}
	}

	LOG_INF("Remappr HID mouse initialized (8 buttons, 16-bit deltas)");
	return 0;
}
