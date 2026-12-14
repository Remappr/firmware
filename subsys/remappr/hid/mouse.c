/*
 * Remappr HID mouse interface — standalone pointer node wired output (§29, M9).
 *
 * One mouse HID interface (8 buttons, 16-bit X/Y deltas, wheel + AC pan) over
 * the shared Remappr usbd core. The report descriptor is byte-identical to the
 * dongle's mouse interface, and the report bytes ARE remappr_radio_mouse_encode()'s
 * 7-byte payload — so the coalesced report from lib/mouse fans here and to the
 * 2.4 GHz link unchanged. See subsys/remappr/hid/include/remappr/hid_mouse.h.
 *
 * The submit never blocks: one report is in flight until the host reads it,
 * a few wait behind it (subsys/remappr/hid/include/remappr/hid_report_queue.h), and motion that
 * waits adds up into the newest waiting report so no delta is lost.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/usbd.h>

#include <remappr/hid_mouse.h>
#include <remappr/hid_report_desc.h>
#include <remappr/hid_report_queue.h>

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

static bool fits(int32_t v, int32_t lo, int32_t hi)
{
	return v >= lo && v <= hi;
}

/* Motion that waits behind the report in flight adds up; a button change, or
 * a sum past a field's range, waits as a report of its own. */
static bool mouse_merge(uint8_t *into, const uint8_t *next)
{
	struct remappr_radio_mouse a;
	struct remappr_radio_mouse b;

	if (remappr_radio_mouse_decode(into, &a) != REMAPPR_RP_OK ||
	    remappr_radio_mouse_decode(next, &b) != REMAPPR_RP_OK || a.buttons != b.buttons) {
		return false;
	}
	const int32_t dx = (int32_t)a.dx + b.dx;
	const int32_t dy = (int32_t)a.dy + b.dy;
	const int32_t wheel = (int32_t)a.wheel + b.wheel;
	const int32_t hwheel = (int32_t)a.hwheel + b.hwheel;

	if (!fits(dx, INT16_MIN, INT16_MAX) || !fits(dy, INT16_MIN, INT16_MAX) ||
	    !fits(wheel, INT8_MIN, INT8_MAX) || !fits(hwheel, INT8_MIN, INT8_MAX)) {
		return false;
	}
	a.dx = (int16_t)dx;
	a.dy = (int16_t)dy;
	a.wheel = (int8_t)wheel;
	a.hwheel = (int8_t)hwheel;
	return remappr_radio_mouse_encode(&a, into) == REMAPPR_RP_OK;
}

REMAPPR_HID_RQ_DEFINE(mouse_q, report_buf, REMAPPR_RADIO_MOUSE_PAYLOAD,
		      CONFIG_REMAPPR_HID_REPORT_QUEUE_DEPTH, mouse_merge);

static const struct device *hid_dev;
static atomic_t iface_ready;

static void mouse_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("HID mouse interface %s", ready ? "ready" : "not ready");
	/* The configuration took its transfers with it, either way. */
	remappr_hid_rq_reset(&mouse_q);
	atomic_set(&iface_ready, ready ? 1 : 0);
}

/* Submit what is in report_buf; a refusal leaves nothing in flight. */
static int mouse_send(void)
{
	int err = hid_device_submit_report(hid_dev, REMAPPR_RADIO_MOUSE_PAYLOAD, report_buf);

	if (err != 0) {
		remappr_hid_rq_reset(&mouse_q);
	}
	return err;
}

/* The host read the report in flight: the next waiting one goes. Wiring this
 * also makes usbd_hid's submit return at once instead of waiting K_FOREVER
 * for the host. */
static void mouse_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	if (remappr_hid_rq_done(&mouse_q, k_uptime_get()) && mouse_send() != 0) {
		LOG_WRN("HID mouse: a waiting report was refused");
	}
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

static const struct hid_device_ops mouse_ops = {
	.iface_ready = mouse_iface_ready,
	.get_report = remappr_usbd_hid_get_report_nop,
	.set_report = mouse_set_report,
	.set_idle = remappr_usbd_hid_set_idle_nop,
	.get_idle = remappr_usbd_hid_get_idle_nop,
	.set_protocol = mouse_set_protocol,
	.output_report = mouse_output_report,
	.input_report_done = mouse_report_done,
};

bool remappr_hid_mouse_ready(void)
{
	/* A suspended bus — the host asleep, or a cable pull on a controller with
	 * no VBUS sensing — never reads the report in flight, so it must read
	 * not-ready, exactly as the keyboard interface does; else reports would
	 * pile up behind it and the host-link arbiter would never fall through
	 * to the dongle / BLE. */
	return atomic_get(&iface_ready) != 0 && remappr_usbd_reachable();
}

int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m)
{
	if (m == NULL) {
		return -EINVAL;
	}
	if (!remappr_hid_mouse_ready()) {
		return -EAGAIN;
	}
	if (remappr_usbd_suspended()) {
		(void)remappr_usbd_wakeup(); /* a click wakes a sleeping host */
		return -EAGAIN;
	}

	/* The radio payload layout doubles as the report layout. */
	uint8_t report[REMAPPR_RADIO_MOUSE_PAYLOAD];

	if (remappr_radio_mouse_encode(m, report) != REMAPPR_RP_OK) {
		return -EINVAL;
	}
	int r = remappr_hid_rq_offer(&mouse_q, report, k_uptime_get(),
				     CONFIG_REMAPPR_HID_REPORT_STALL_MS);

	return r == REMAPPR_HID_RQ_SEND ? mouse_send() : r;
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

	err = remappr_usbd_start();
	if (err) {
		return err;
	}

	LOG_INF("Remappr HID mouse initialized (8 buttons, 16-bit deltas)");
	return 0;
}
