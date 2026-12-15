/*
 * Remappr HID gamepad interface — standalone joystick node wired output
 * (docs/plans/input-layout-joystick-plan.md §4).
 *
 * One gamepad (or joystick) HID interface over the shared Remappr usbd core:
 * 32 buttons, an 8-way hat, six 16-bit axes, 17 bytes, no report id. The
 * application usage follows the board's remappr,input-layout form. See
 * subsys/remappr/hid/include/remappr/hid_gamepad.h.
 *
 * The submit never blocks: one report is in flight until the host reads it
 * and a few wait behind it (subsys/remappr/hid/include/remappr/hid_report_queue.h). A report is
 * a state, so a waiting one takes newer axes into itself; a button or hat
 * change waits as its own, so a short press still reaches the host.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — USB HID interface mirroring subsys/remappr/hid/mouse.c; ops table is Zephyr's

#include <string.h>

#include <remappr/usbd.h>

#include <remappr/hid_gamepad.h>
#include <remappr/hid_report_desc.h>
#include <remappr/hid_report_queue.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/usb/class/hid.h>

#include <dt-bindings/remappr/input_layout.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

/* A flight stick enumerates as a Joystick, anything else as a Gamepad. */
#define LAYOUT_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_input_layout)
#if DT_NODE_EXISTS(LAYOUT_NODE) && \
	DT_PROP_OR(LAYOUT_NODE, form, 0) == INPUT_FORM_FLIGHTSTICK
#define APP_USAGE HID_USAGE_GEN_DESKTOP_JOYSTICK
#else
#define APP_USAGE HID_USAGE_GEN_DESKTOP_GAMEPAD
#endif

static const uint8_t gamepad_report_desc[] = {
	REMAPPR_HID_GAMEPAD_REPORT_DESC(APP_USAGE)
};

UDC_STATIC_BUF_DEFINE(report_buf, REMAPPR_JOY_REPORT_LEN);

/* The report leads with its buttons (u32) and hat (one byte); the axes follow
 * (lib/joystick remappr_joy_report_encode). */
#define GAMEPAD_DIGITAL_LEN 5U

static bool gamepad_merge(uint8_t *into, const uint8_t *next)
{
	if (memcmp(into, next, GAMEPAD_DIGITAL_LEN) != 0) {
		return false;
	}
	memcpy(into, next, REMAPPR_JOY_REPORT_LEN);
	return true;
}

REMAPPR_HID_RQ_DEFINE(gamepad_q, report_buf, REMAPPR_JOY_REPORT_LEN,
		      CONFIG_REMAPPR_HID_REPORT_QUEUE_DEPTH, gamepad_merge);

static const struct device *hid_dev;
static atomic_t iface_ready;

static void gamepad_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("HID gamepad interface %s", ready ? "ready" : "not ready");
	/* The configuration took its transfers with it, either way. */
	remappr_hid_rq_reset(&gamepad_q);
	atomic_set(&iface_ready, ready ? 1 : 0);
}

/* Submit what is in report_buf; a refusal leaves nothing in flight. */
static int gamepad_send(void)
{
	int err = hid_device_submit_report(hid_dev, REMAPPR_JOY_REPORT_LEN, report_buf);

	if (err != 0) {
		remappr_hid_rq_reset(&gamepad_q);
	}
	return err;
}

/* The host read the report in flight: the next waiting one goes. Wiring this
 * also makes usbd_hid's submit return at once instead of waiting K_FOREVER
 * for the host. */
static void gamepad_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	if (remappr_hid_rq_done(&gamepad_q, k_uptime_get()) && gamepad_send() != 0) {
		LOG_WRN("HID gamepad: a waiting report was refused");
	}
}

static int gamepad_set_report(const struct device *dev, const uint8_t type,
			      const uint8_t id, const uint16_t len,
			      const uint8_t *const buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(len);
	ARG_UNUSED(buf);
	/* No OUTPUT report (rumble is a later step). */
	return type == HID_REPORT_TYPE_OUTPUT ? -ENOTSUP : 0;
}

static void gamepad_set_protocol(const struct device *dev, const uint8_t proto)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(proto);
}

static void gamepad_output_report(const struct device *dev, const uint16_t len,
				  const uint8_t *const buf)
{
	(void)gamepad_set_report(dev, HID_REPORT_TYPE_OUTPUT, 0U, len, buf);
}

static const struct hid_device_ops gamepad_ops = {
	.iface_ready = gamepad_iface_ready,
	.get_report = remappr_usbd_hid_get_report_nop,
	.set_report = gamepad_set_report,
	.set_idle = remappr_usbd_hid_set_idle_nop,
	.get_idle = remappr_usbd_hid_get_idle_nop,
	.set_protocol = gamepad_set_protocol,
	.output_report = gamepad_output_report,
	.input_report_done = gamepad_report_done,
};

bool remappr_hid_gamepad_ready(void)
{
	/* A suspended bus never reads the report in flight: it must read
	 * not-ready, as on the mouse and keyboard interfaces. */
	return atomic_get(&iface_ready) != 0 && remappr_usbd_reachable();
}

int remappr_hid_gamepad_submit(const uint8_t report[REMAPPR_JOY_REPORT_LEN])
{
	if (report == NULL) {
		return -EINVAL;
	}
	if (!remappr_hid_gamepad_ready()) {
		return -EAGAIN;
	}
	if (remappr_usbd_suspended()) {
		(void)remappr_usbd_wakeup(); /* nothing is read until it resumes */
		return -EAGAIN;
	}
	int r = remappr_hid_rq_offer(&gamepad_q, report, k_uptime_get(),
				     CONFIG_REMAPPR_HID_REPORT_STALL_MS);

	return r == REMAPPR_HID_RQ_SEND ? gamepad_send() : r;
}

int remappr_hid_gamepad_register(void)
{
	int err;

	hid_dev = DEVICE_DT_GET(DT_NODELABEL(hid_gamepad));
	if (!device_is_ready(hid_dev)) {
		LOG_ERR("HID gamepad device not ready");
		return -ENODEV;
	}

	err = hid_device_register(hid_dev, gamepad_report_desc,
				  sizeof(gamepad_report_desc), &gamepad_ops);
	if (err) {
		LOG_ERR("Failed to register HID gamepad device (%d)", err);
	}
	return err;
}

int remappr_hid_gamepad_init(void)
{
	int err = remappr_hid_gamepad_register();

	if (err) {
		return err;
	}

	err = remappr_usbd_start();
	if (err) {
		return err;
	}

	LOG_INF("Remappr HID %s initialized (32 buttons, hat, 6 axes)",
		APP_USAGE == HID_USAGE_GEN_DESKTOP_JOYSTICK ? "joystick" : "gamepad");
	return 0;
}
