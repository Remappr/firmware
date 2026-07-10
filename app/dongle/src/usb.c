/*
 * Remappr dongle composite USB HID device (architecture plan §15, M7.3b).
 *
 * Five interfaces over the shared Remappr usbd core: a boot keyboard (the fixed
 * 8-byte 6KRO report, so a BIOS/UEFI can type even without SET_PROTOCOL(Boot))
 * and a separate NKRO keyboard (the 16-byte bitmap, in report protocol) — both
 * fed from the one radio KBD payload and byte-identical to the keyboard node's
 * interfaces; mouse (8 buttons, 16-bit deltas, wheel + AC pan — the wire payload
 * layout of remappr_radio_mouse_encode() IS the report layout); and one-slot
 * arrays for consumer and system control usages. The vendor control interface
 * (§18 bridge) is a separate registration.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "usb.h"

#include <string.h>

#include <remappr/hid_report.h>
#include <remappr/hid_report_desc.h>
#include <remappr/usbd.h>
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h> /* RUCP §6 host control leg */
#endif

#include <zephyr/kernel.h>
#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h> /* persist the SET_NKRO choice (§5.9) */
#endif
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/usb/class/hid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_dongle_usb, LOG_LEVEL_INF);

/* ---- report descriptors ----------------------------------------------------- */

/* Shared with subsys/remappr/hid (single source of truth): the dongle replays a
 * radio KBD/mouse/consumer/system payload verbatim, so these MUST stay
 * byte-identical to the node interfaces — see remappr/hid_report_desc.h. */
static const uint8_t kbd_report_desc[] = {REMAPPR_HID_KBD_REPORT_DESC};
static const uint8_t nkro_report_desc[] = {REMAPPR_HID_NKRO_REPORT_DESC};
static const uint8_t mouse_report_desc[] = {REMAPPR_HID_MOUSE_REPORT_DESC};
static const uint8_t consumer_report_desc[] = {REMAPPR_HID_CONSUMER_REPORT_DESC};
static const uint8_t system_report_desc[] = {REMAPPR_HID_SYSTEM_REPORT_DESC};

/* ---- per-interface state ----------------------------------------------------- */

enum dongle_iface {
	IFACE_KBD = 0,
	IFACE_NKRO,
	IFACE_MOUSE,
	IFACE_CONSUMER,
	IFACE_SYSTEM,
	IFACE_COUNT,
};

UDC_STATIC_BUF_DEFINE(kbd_buf, REMAPPR_KBD_BOOT_LEN);
UDC_STATIC_BUF_DEFINE(nkro_buf, REMAPPR_KBD_NKRO_LEN);
UDC_STATIC_BUF_DEFINE(mouse_buf, REMAPPR_RADIO_MOUSE_PAYLOAD);
UDC_STATIC_BUF_DEFINE(consumer_buf, 2);
UDC_STATIC_BUF_DEFINE(system_buf, 2);

static const struct device *iface_dev[IFACE_COUNT];
static atomic_t iface_ready_bits;
static atomic_t kbd_protocol = ATOMIC_INIT(HID_PROTOCOL_REPORT);
/* 6KRO by default: relayed keystrokes go out the boot keyboard interface so a
 * BIOS/UEFI reading the boot endpoint in report-default (no SET_PROTOCOL(Boot))
 * still types. NKRO over the dongle is opt-in (app-driven via a later RUCP verb)
 * — see the routing in remappr_dongle_usb_kbd. */
static atomic_t kbd_nkro_enabled = ATOMIC_INIT(0);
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

/* ---- NKRO routing preference (DONGLE.SET_NKRO, §5.9 verb 0x07) --------------- */

#if defined(CONFIG_SETTINGS)
#define NKRO_SETTINGS_KEY "remappr/nkro" /* 1 B: 0 = boot 6KRO, 1 = NKRO */

static int nkro_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	uint8_t v;

	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len >= 1U && read_cb(cb_arg, &v, 1) == 1) {
		atomic_set(&kbd_nkro_enabled, v != 0U ? 1 : 0);
	}
	return 0;
}
#endif /* CONFIG_SETTINGS */

/* Restore the persisted preference at bring-up (before bonds' own settings
 * load — settings_subsys_init() is idempotent, so double-init is harmless). */
static void nkro_pref_load(void)
{
#if defined(CONFIG_SETTINGS)
	if (settings_subsys_init() == 0) {
		(void)settings_load_subtree_direct(NKRO_SETTINGS_KEY,
						   nkro_load_cb, NULL);
	}
#endif
}

void remappr_dongle_usb_nkro_set(bool enabled)
{
	if ((atomic_get(&kbd_nkro_enabled) != 0) == enabled) {
		return; /* no change — skip the settings write (flash wear) */
	}
	atomic_set(&kbd_nkro_enabled, enabled ? 1 : 0);
#if defined(CONFIG_SETTINGS)
	uint8_t v = enabled ? 1U : 0U;

	(void)settings_save_one(NKRO_SETTINGS_KEY, &v, sizeof(v));
#endif
	LOG_INF("keyboard routing: %s", enabled ? "NKRO" : "boot 6KRO");
}

bool remappr_dongle_usb_nkro_get(void)
{
	return atomic_get(&kbd_nkro_enabled) != 0;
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
	nkro_pref_load();

	static const struct {
		const struct device *dev;
		const uint8_t *desc;
		size_t desc_len;
	} ifaces[IFACE_COUNT] = {
		[IFACE_KBD] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_kbd)),
			kbd_report_desc, sizeof(kbd_report_desc),
		},
		[IFACE_NKRO] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_nkro)),
			nkro_report_desc, sizeof(nkro_report_desc),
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

	LOG_INF("Composite HID up (kbd + nkro + mouse + consumer + system)");
	return 0;
}

int remappr_dongle_usb_kbd(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	size_t len;

	if (!iface_ready(IFACE_KBD)) {
		return -EAGAIN;
	}

	/* Latch the protocol ONCE: set_protocol() can flip it from another context,
	 * so a single read keeps the routing decision and the report build coherent.
	 * Report protocol -> the full 16-byte NKRO bitmap on the NKRO interface (the
	 * radio payload replays verbatim); boot protocol -> the 8-byte 6KRO report
	 * on the boot keyboard interface (which a BIOS/UEFI can parse). Exactly one
	 * interface carries the keys; on a mode switch we release the other so it
	 * holds no stale keys. */
	const atomic_val_t proto = atomic_get(&kbd_protocol);
	const bool use_nkro = atomic_get(&kbd_nkro_enabled) != 0 &&
			      (proto != HID_PROTOCOL_BOOT) &&
			      iface_ready(IFACE_NKRO);

	static int last_nkro = -1; /* -1 = nothing sent yet (both interfaces idle) */

	if (last_nkro != -1 && last_nkro != (int)use_nkro) {
		if (use_nkro) {
			memset(kbd_buf, 0, REMAPPR_KBD_BOOT_LEN);
			(void)hid_device_submit_report(iface_dev[IFACE_KBD],
						       REMAPPR_KBD_BOOT_LEN,
						       kbd_buf);
		} else {
			memset(nkro_buf, 0, REMAPPR_KBD_NKRO_LEN);
			(void)hid_device_submit_report(iface_dev[IFACE_NKRO],
						       REMAPPR_KBD_NKRO_LEN,
						       nkro_buf);
		}
	}
	last_nkro = (int)use_nkro;

	if (use_nkro) {
		memcpy(nkro_buf, nkro, REMAPPR_KBD_NKRO_LEN);
		return hid_device_submit_report(iface_dev[IFACE_NKRO],
						REMAPPR_KBD_NKRO_LEN, nkro_buf);
	}

	struct remappr_kbd_state state;

	state.modifiers = nkro[0];
	memcpy(state.bitmap, &nkro[1], REMAPPR_KBD_BITMAP_BYTES);

	len = remappr_kbd_build_boot(&state, kbd_buf);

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
