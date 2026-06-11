/*
 * Remappr HID keyboard interface — boot 6KRO + NKRO report path.
 *
 * Owns the keyboard state (modifier byte + a 120-bit NKRO bitmap) and the
 * report buffer. Report protocol (the host default) sends the NKRO bitmap;
 * boot protocol (BIOS) sends the fixed 8-byte 6KRO report derived from the
 * same bitmap. The descriptor describes the report-protocol format only; boot
 * is negotiated by the boot subclass on the interface (protocol-code =
 * "keyboard" in devicetree).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "usbd.h"

#include <remappr/hid.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

/* NKRO report: [modifiers:1][bitmap:15] = 16 bytes; bitmap covers usages 0..119. */
#define NKRO_BITMAP_BYTES 15
#define NKRO_REPORT_LEN   (1 + NKRO_BITMAP_BYTES)

/* Boot report: [modifiers][reserved][6 usages] = 8 bytes. */
#define BOOT_REPORT_LEN   8
#define BOOT_KEY_SLOTS    6

#define REPORT_BUF_LEN    NKRO_REPORT_LEN

/*
 * NKRO keyboard report descriptor: a modifier byte followed by a bitmap of
 * usages 0x00..0x77. No report ID (single report).
 */
static const uint8_t kbd_report_desc[] = {
	HID_USAGE_PAGE(HID_USAGE_GEN_DESKTOP),
	HID_USAGE(HID_USAGE_GEN_DESKTOP_KEYBOARD),
	HID_COLLECTION(HID_COLLECTION_APPLICATION),
		/* Modifier byte (usages 0xE0..0xE7). */
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),
		HID_USAGE_MIN8(0xE0),
		HID_USAGE_MAX8(0xE7),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX8(1),
		HID_REPORT_SIZE(1),
		HID_REPORT_COUNT(8),
		HID_INPUT(0x02), /* Data,Var,Abs */
		/* NKRO bitmap (usages 0x00..0x77). */
		HID_USAGE_PAGE(HID_USAGE_GEN_KEYBOARD),
		HID_USAGE_MIN8(0x00),
		HID_USAGE_MAX8(REMAPPR_HID_USAGE_MAX),
		HID_LOGICAL_MIN8(0),
		HID_LOGICAL_MAX8(1),
		HID_REPORT_SIZE(1),
		HID_REPORT_COUNT(REMAPPR_HID_USAGE_MAX + 1),
		HID_INPUT(0x02), /* Data,Var,Abs */
	HID_END_COLLECTION,
};

UDC_STATIC_BUF_DEFINE(report_buf, REPORT_BUF_LEN);

static const struct device *hid_dev;
static struct usbd_context *usbd_ctx;
static atomic_t iface_ready;
static atomic_t protocol = ATOMIC_INIT(HID_PROTOCOL_REPORT);

/* Keyboard state, owned by the caller's thread (single writer). */
static uint8_t kbd_modifiers;
static uint8_t kbd_bitmap[NKRO_BITMAP_BYTES];

static void kbd_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("HID interface %s", ready ? "ready" : "not ready");
	atomic_set(&iface_ready, ready ? 1 : 0);
}

static int kbd_get_report(const struct device *dev, const uint8_t type,
			  const uint8_t id, const uint16_t len, uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	return 0;
}

static int kbd_set_report(const struct device *dev, const uint8_t type,
			  const uint8_t id, const uint16_t len,
			  const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);

	if (type != HID_REPORT_TYPE_OUTPUT) {
		return -ENOTSUP;
	}

	/* LED OUTPUT report (NumLock/CapsLock/ScrollLock). M1: log only; the
	 * host->node HID_LED_STATE path (§7) is wired in a later milestone.
	 */
	if (len >= 1) {
		LOG_DBG("Host LED state 0x%02x", buf[0]);
	}

	return 0;
}

static void kbd_set_idle(const struct device *dev, const uint8_t id,
			 const uint32_t duration)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(duration);
}

static uint32_t kbd_get_idle(const struct device *dev, const uint8_t id)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	return 0;
}

static void kbd_set_protocol(const struct device *dev, const uint8_t proto)
{
	ARG_UNUSED(dev);
	LOG_INF("Protocol: %s", proto == HID_PROTOCOL_BOOT ? "boot" : "report");
	atomic_set(&protocol, proto);
}

static void kbd_output_report(const struct device *dev, const uint16_t len,
			      const uint8_t *const buf)
{
	(void)kbd_set_report(dev, HID_REPORT_TYPE_OUTPUT, 0U, len, buf);
}

static struct hid_device_ops kbd_ops = {
	.iface_ready = kbd_iface_ready,
	.get_report = kbd_get_report,
	.set_report = kbd_set_report,
	.set_idle = kbd_set_idle,
	.get_idle = kbd_get_idle,
	.set_protocol = kbd_set_protocol,
	.output_report = kbd_output_report,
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

bool remappr_hid_ready(void)
{
	return atomic_get(&iface_ready) != 0;
}

void remappr_hid_set_key(uint8_t usage, bool pressed)
{
	if (usage == 0U || usage > REMAPPR_HID_USAGE_MAX) {
		return;
	}

	if (pressed) {
		kbd_bitmap[usage / 8U] |= BIT(usage % 8U);
	} else {
		kbd_bitmap[usage / 8U] &= ~BIT(usage % 8U);
	}
}

void remappr_hid_set_modifiers(uint8_t modifiers)
{
	kbd_modifiers = modifiers;
}

static uint16_t build_boot_report(uint8_t *buf)
{
	uint8_t slot = 0;

	memset(buf, 0, BOOT_REPORT_LEN);
	buf[0] = kbd_modifiers;

	for (uint16_t usage = 0; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
		if (kbd_bitmap[usage / 8U] & BIT(usage % 8U)) {
			if (slot >= BOOT_KEY_SLOTS) {
				/* Too many keys for boot 6KRO: ErrorRollOver. */
				memset(&buf[2], 0x01, BOOT_KEY_SLOTS);
				break;
			}
			buf[2 + slot++] = (uint8_t)usage;
		}
	}

	return BOOT_REPORT_LEN;
}

static uint16_t build_nkro_report(uint8_t *buf)
{
	buf[0] = kbd_modifiers;
	memcpy(&buf[1], kbd_bitmap, NKRO_BITMAP_BYTES);
	return NKRO_REPORT_LEN;
}

int remappr_hid_submit(void)
{
	uint16_t len;

	if (!remappr_hid_ready()) {
		return -EAGAIN;
	}

	if (atomic_get(&protocol) == HID_PROTOCOL_BOOT) {
		len = build_boot_report(report_buf);
	} else {
		len = build_nkro_report(report_buf);
	}

	return hid_device_submit_report(hid_dev, len, report_buf);
}

int remappr_hid_init(void)
{
	int err;

	hid_dev = DEVICE_DT_GET_ONE(zephyr_hid_device);
	if (!device_is_ready(hid_dev)) {
		LOG_ERR("HID device not ready");
		return -ENODEV;
	}

	err = hid_device_register(hid_dev, kbd_report_desc,
				  sizeof(kbd_report_desc), &kbd_ops);
	if (err) {
		LOG_ERR("Failed to register HID device (%d)", err);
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

	LOG_INF("Remappr HID keyboard initialized (boot 6KRO + NKRO)");
	return 0;
}
