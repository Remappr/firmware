/*
 * Remappr dongle composite USB HID device (architecture plan §15, M7.3b).
 *
 * Four interfaces over the shared Remappr usbd core: keyboard (boot-capable,
 * NKRO in report protocol — descriptor identical to the keyboard node's, so
 * the dongle replays the 16-byte radio payload verbatim), mouse (8 buttons,
 * 16-bit deltas, wheel + AC pan — the wire payload layout of
 * remappr_radio_mouse_encode() IS the report layout), and one-slot arrays
 * for consumer and system control usages. The vendor control interface
 * (§18 bridge) comes in a later milestone.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "usb.h"

#include <string.h>

#include <remappr/hid_report.h>
#include <remappr/usbd.h>
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h> /* RUCP §6 host control leg */
#endif

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/usb/class/hid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_dongle_usb, LOG_LEVEL_INF);

/* ---- report descriptors ----------------------------------------------------- */

/* NKRO keyboard: modifier byte + usage bitmap 0x00..0x77 — byte-identical to
 * subsys/remappr/hid so a radio KBD payload is submitted unchanged. */
static const uint8_t kbd_report_desc[] = {
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),
	HID_USAGE(HID_USAGE_GEN_DESKTOP_KEYBOARD),
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),
		HID_USAGE_MIN8(0xE0),
		HID_USAGE_MAX8(0xE7),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX8(1),
		HID_REPORT_SIZE(1),
		HID_REPORT_COUNT(8),
		HID_INPUT(0x02), /* Data,Var,Abs */
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),
		HID_USAGE_MIN8(0x00),
		HID_USAGE_MAX8(REMAPPR_KBD_USAGE_MAX),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX8(1),
		HID_REPORT_SIZE(1),
		HID_REPORT_COUNT(REMAPPR_KBD_USAGE_MAX + 1),
		HID_INPUT(0x02), /* Data,Var,Abs */
	HID_END_COLLECTION,
};

/* Mouse: [buttons u8 | dx i16 | dy i16 | wheel i8 | pan i8] = 7 bytes,
 * matching the §15 radio mouse payload field-for-field. */
static const uint8_t mouse_report_desc[] = {
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),
	HID_USAGE(HID_USAGE_GEN_DESKTOP_MOUSE),
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		HID_USAGE(HID_USAGE_GEN_DESKTOP_POINTER),
		HID_COLLECTION(HID_COLLECTION_PHYSICAL),
			HID_USAGE_PAGE(HID_USAGE_GEN_BUTTON),
			HID_USAGE_MIN8(0x01),
			HID_USAGE_MAX8(0x08),
			HID_LOGICAL_MIN8(0),
			HID_LOGICAL_MAX8(1),
			HID_REPORT_SIZE(1),
			HID_REPORT_COUNT(8),
			HID_INPUT(0x02), /* Data,Var,Abs */
			HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),
			HID_USAGE(HID_USAGE_GEN_DESKTOP_X),
			HID_USAGE(HID_USAGE_GEN_DESKTOP_Y),
			HID_LOGICAL_MIN16(0x01, 0x80), /* -32767 */
			HID_LOGICAL_MAX16(0xFF, 0x7F), /*  32767 */
			HID_REPORT_SIZE(16),
			HID_REPORT_COUNT(2),
			HID_INPUT(0x06), /* Data,Var,Rel */
			HID_USAGE(HID_USAGE_GEN_DESKTOP_WHEEL),
			HID_LOGICAL_MIN8(-127),
			HID_LOGICAL_MAX8(127),
			HID_REPORT_SIZE(8),
			HID_REPORT_COUNT(1),
			HID_INPUT(0x06), /* Data,Var,Rel */
			HID_USAGE_PAGE(0x0C), /* Consumer */
			HID_USAGE16(0x0238), /* AC Pan */
			HID_REPORT_SIZE(8),
			HID_REPORT_COUNT(1),
			HID_INPUT(0x06), /* Data,Var,Rel */
		HID_END_COLLECTION,
	HID_END_COLLECTION,
};

/* Consumer control: one 16-bit array slot carrying the active usage
 * (0 = nothing pressed) — the §15 full-state consumer model. */
static const uint8_t consumer_report_desc[] = {
	HID_USAGE_PAGE(0x0C), /* Consumer */
	HID_USAGE(0x01),      /* Consumer Control */
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX16(0xFF, 0x0F), /* 0x0FFF */
		HID_USAGE_MIN8(0),
		HID_USAGE_MAX16(0xFF, 0x0F),
		HID_REPORT_SIZE(16),
		HID_REPORT_COUNT(1),
		HID_INPUT(0x00), /* Data,Array,Abs */
	HID_END_COLLECTION,
};

/* System control: one 16-bit array slot for the GD system usages
 * (0x81 power down / 0x82 sleep / 0x83 wake, 0 = released). */
static const uint8_t system_report_desc[] = {
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),
	HID_USAGE(0x80), /* System Control */
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX16(0xB7, 0x00),
		HID_USAGE_MIN8(0),
		HID_USAGE_MAX16(0xB7, 0x00),
		HID_REPORT_SIZE(16),
		HID_REPORT_COUNT(1),
		HID_INPUT(0x00), /* Data,Array,Abs */
	HID_END_COLLECTION,
};

/* ---- per-interface state ----------------------------------------------------- */

enum dongle_iface {
	IFACE_KBD = 0,
	IFACE_MOUSE,
	IFACE_CONSUMER,
	IFACE_SYSTEM,
	IFACE_COUNT,
};

UDC_STATIC_BUF_DEFINE(kbd_buf, REMAPPR_KBD_NKRO_LEN);
UDC_STATIC_BUF_DEFINE(mouse_buf, REMAPPR_RADIO_MOUSE_PAYLOAD);
UDC_STATIC_BUF_DEFINE(consumer_buf, 2);
UDC_STATIC_BUF_DEFINE(system_buf, 2);

static const struct device *iface_dev[IFACE_COUNT];
static atomic_t iface_ready_bits;
static atomic_t kbd_protocol = ATOMIC_INIT(HID_PROTOCOL_REPORT);
static struct usbd_context *usbd_ctx;

static enum dongle_iface iface_of(const struct device *dev)
{
	for (int i = 0; i < IFACE_COUNT; i++) {
		if (iface_dev[i] == dev) {
			return (enum dongle_iface)i;
		}
	}
	__ASSERT_NO_MSG(false);
	return IFACE_KBD;
}

static void iface_ready_cb(const struct device *dev, const bool ready)
{
	enum dongle_iface i = iface_of(dev);

	LOG_INF("HID interface %d %s", i, ready ? "ready" : "not ready");
	if (ready) {
		atomic_or(&iface_ready_bits, BIT(i));
	} else {
		atomic_and(&iface_ready_bits, ~BIT(i));
	}
}

static bool iface_ready(enum dongle_iface i)
{
	return (atomic_get(&iface_ready_bits) & BIT(i)) != 0;
}

static int dongle_get_report(const struct device *dev, const uint8_t type,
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

static int dongle_set_report(const struct device *dev, const uint8_t type,
			     const uint8_t id, const uint16_t len,
			     const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);

	if (type != HID_REPORT_TYPE_OUTPUT) {
		return -ENOTSUP;
	}

	/* Keyboard LED OUTPUT report. Relaying LED state back over the radio
	 * (§15 downlink) is a later milestone; log only. */
	if (len >= 1) {
		LOG_DBG("Host LED state 0x%02x", buf[0]);
	}

	return 0;
}

static void dongle_set_idle(const struct device *dev, const uint8_t id,
			    const uint32_t duration)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(duration);
}

static uint32_t dongle_get_idle(const struct device *dev, const uint8_t id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	return 0;
}

static void dongle_set_protocol(const struct device *dev, const uint8_t proto)
{
	if (iface_of(dev) == IFACE_KBD) {
		LOG_INF("Keyboard protocol: %s",
			proto == HID_PROTOCOL_BOOT ? "boot" : "report");
		atomic_set(&kbd_protocol, proto);
	}
}

static void dongle_output_report(const struct device *dev, const uint16_t len,
				 const uint8_t *const buf)
{
	(void)dongle_set_report(dev, HID_REPORT_TYPE_OUTPUT, 0U, len, buf);
}

static struct hid_device_ops dongle_hid_ops = {
	.iface_ready = iface_ready_cb,
	.get_report = dongle_get_report,
	.set_report = dongle_set_report,
	.set_idle = dongle_set_idle,
	.get_idle = dongle_get_idle,
	.set_protocol = dongle_set_protocol,
	.output_report = dongle_output_report,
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

/* ---- public API --------------------------------------------------------------- */

int remappr_dongle_usb_init(void)
{
	static const struct {
		const struct device *dev;
		const uint8_t *desc;
		size_t desc_len;
	} ifaces[IFACE_COUNT] = {
		[IFACE_KBD] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_kbd)),
			kbd_report_desc, sizeof(kbd_report_desc),
		},
		[IFACE_MOUSE] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_mouse)),
			mouse_report_desc, sizeof(mouse_report_desc),
		},
		[IFACE_CONSUMER] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_consumer)),
			consumer_report_desc, sizeof(consumer_report_desc),
		},
		[IFACE_SYSTEM] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_system)),
			system_report_desc, sizeof(system_report_desc),
		},
	};
	int err;

	for (int i = 0; i < IFACE_COUNT; i++) {
		if (!device_is_ready(ifaces[i].dev)) {
			LOG_ERR("HID device %d not ready", i);
			return -ENODEV;
		}

		err = hid_device_register(ifaces[i].dev, ifaces[i].desc,
					  ifaces[i].desc_len, &dongle_hid_ops);
		if (err) {
			LOG_ERR("Failed to register HID device %d (%d)", i, err);
			return err;
		}

		iface_dev[i] = ifaces[i].dev;
	}

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Register the RUCP §6 control interface on the SAME usbd device, before it
	 * is brought up below (the shared core enumerates every registered HID). */
	err = remappr_control_usb_init();
	if (err) {
		LOG_ERR("Control HID register failed (%d)", err);
		return err;
	}
#endif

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

	LOG_INF("Composite HID up (kbd + mouse + consumer + system)");
	return 0;
}

int remappr_dongle_usb_kbd(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	size_t len;

	if (!iface_ready(IFACE_KBD)) {
		return -EAGAIN;
	}

	/* Latch the protocol ONCE: set_protocol() can flip it from another context,
	 * so a single read keeps the format decision and the report build coherent —
	 * never a boot-format length on a report-format buffer (Phase I hardening). */
	const atomic_val_t proto = atomic_get(&kbd_protocol);

	if (proto == HID_PROTOCOL_BOOT) {
		struct remappr_kbd_state state;

		state.modifiers = nkro[0];
		memcpy(state.bitmap, &nkro[1], REMAPPR_KBD_BITMAP_BYTES);
		len = remappr_kbd_build_boot(&state, kbd_buf);
	} else {
		memcpy(kbd_buf, nkro, REMAPPR_KBD_NKRO_LEN);
		len = REMAPPR_KBD_NKRO_LEN;
	}

	return hid_device_submit_report(iface_dev[IFACE_KBD], len, kbd_buf);
}

int remappr_dongle_usb_mouse(const struct remappr_radio_mouse *m)
{
	if (!iface_ready(IFACE_MOUSE)) {
		return -EAGAIN;
	}

	/* The radio payload layout doubles as the report layout. */
	if (remappr_radio_mouse_encode(m, mouse_buf) != REMAPPR_RP_OK) {
		return -EINVAL;
	}

	return hid_device_submit_report(iface_dev[IFACE_MOUSE],
					REMAPPR_RADIO_MOUSE_PAYLOAD, mouse_buf);
}

int remappr_dongle_usb_consumer(uint16_t usage)
{
	if (!iface_ready(IFACE_CONSUMER)) {
		return -EAGAIN;
	}

	sys_put_le16(usage, consumer_buf);
	return hid_device_submit_report(iface_dev[IFACE_CONSUMER], 2,
					consumer_buf);
}

int remappr_dongle_usb_system(uint8_t usage)
{
	if (!iface_ready(IFACE_SYSTEM)) {
		return -EAGAIN;
	}

	sys_put_le16(usage, system_buf);
	return hid_device_submit_report(iface_dev[IFACE_SYSTEM], 2, system_buf);
}
