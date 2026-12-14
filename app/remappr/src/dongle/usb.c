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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "usb.h"

#include <string.h>

#include <remappr/app_loop.h>
#include <remappr/dongle_report_fifo.h>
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
LOG_MODULE_REGISTER(remappr_dongle_usb, CONFIG_REMAPPR_DONGLE_LOG_LEVEL);

/* ---- report descriptors ----------------------------------------------------- */

/* Shared with subsys/remappr/hid (single source of truth): the dongle replays a
 * radio KBD/mouse/consumer/system payload verbatim, so these MUST stay
 * byte-identical to the node interfaces — see remappr/hid_report_desc.h. */
static const uint8_t kbd_report_desc[] = {REMAPPR_HID_KBD_REPORT_DESC};
static const uint8_t nkro_report_desc[] = {REMAPPR_HID_NKRO_REPORT_DESC};
static const uint8_t mouse_report_desc[] = {REMAPPR_HID_MOUSE_REPORT_DESC};
static const uint8_t consumer_report_desc[] = {REMAPPR_HID_CONSUMER_REPORT_DESC};
static const uint8_t system_report_desc[] = {REMAPPR_HID_SYSTEM_REPORT_DESC};
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
/* The joystick node's descriptor with the Gamepad usage: a flight stick behind
 * the dongle enumerates as a gamepad too (one interface for every joystick). */
static const uint8_t gamepad_report_desc[] = {
	REMAPPR_HID_GAMEPAD_REPORT_DESC(HID_USAGE_GEN_DESKTOP_GAMEPAD)
};
#endif

/* ---- per-interface state ----------------------------------------------------- */

enum dongle_iface {
	IFACE_KBD = 0,
	IFACE_NKRO,
	IFACE_MOUSE,
	IFACE_CONSUMER,
	IFACE_SYSTEM,
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
	IFACE_GAMEPAD,
#endif
	IFACE_COUNT,
};

UDC_STATIC_BUF_DEFINE(kbd_buf, REMAPPR_KBD_BOOT_LEN);
UDC_STATIC_BUF_DEFINE(nkro_buf, REMAPPR_KBD_NKRO_LEN);
UDC_STATIC_BUF_DEFINE(mouse_buf, REMAPPR_RADIO_MOUSE_PAYLOAD);
UDC_STATIC_BUF_DEFINE(consumer_buf, 2);
UDC_STATIC_BUF_DEFINE(system_buf, 2);
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
UDC_STATIC_BUF_DEFINE(gamepad_buf, REMAPPR_RADIO_GAMEPAD_PAYLOAD);
#endif

static const struct device *iface_dev[IFACE_COUNT];
static atomic_t iface_ready_bits;
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
/* The gamepad interface is on the bus only while a joystick is online. */
static const char *gamepad_class;
static atomic_t gamepad_attached;
#endif
static atomic_t kbd_protocol = ATOMIC_INIT(HID_PROTOCOL_REPORT);
/* 6KRO by default: relayed keystrokes go out the boot keyboard interface so a
 * BIOS/UEFI reading the boot endpoint in report-default (no SET_PROTOCOL(Boot))
 * still types. NKRO over the dongle is opt-in (app-driven via a later RUCP verb)
 * — see the routing in remappr_dongle_usb_kbd. */
static atomic_t kbd_nkro_enabled = ATOMIC_INIT(0);

/* ---- non-blocking, zero-copy-safe submit -------------------------------------
 * dongle_hid_ops carries input_report_done, which makes usbd_hid's submit
 * asynchronous. Without it the class blocks K_FOREVER until the host polls the
 * IN endpoint, and the single receiver loop — which also runs the beacon
 * schedule for every node — froze on any interface the host never reads (a
 * BIOS that polls only the boot interface, mouse/media keys in the BIOS, a
 * suspended host). usbd_hid submits ZERO-COPY: the endpoint reads the report
 * buffer itself when the host polls, so a buffer must not be rewritten until
 * its completion. iface_free[] is that per-buffer in-flight flag (count 1 =
 * free) and the bounded wait. A report that cannot get its buffer within
 * submit_timeout_ms (default 0) waits IN ORDER in iface_q[] — so a press and
 * its release inside one host poll gap both reach the host — and goes out as
 * soon as the completion wakes the loop (remappr_dongle_usb_flush()); only a
 * full queue folds into its newest entry. iface_q[] is touched only by the
 * receiver loop. */
static struct k_sem iface_free[IFACE_COUNT];
/* Wait for a busy report buffer (CONFIG_REMAPPR_DONGLE_HID_SUBMIT_TIMEOUT_MS,
 * or a pushed config's value). Written and read on the receiver loop. */
static uint32_t submit_timeout_ms = CONFIG_REMAPPR_DONGLE_HID_SUBMIT_TIMEOUT_MS;
static uint8_t *const iface_buf[IFACE_COUNT] = {
	[IFACE_KBD] = kbd_buf,
	[IFACE_NKRO] = nkro_buf,
	[IFACE_MOUSE] = mouse_buf,
	[IFACE_CONSUMER] = consumer_buf,
	[IFACE_SYSTEM] = system_buf,
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
	[IFACE_GAMEPAD] = gamepad_buf,
#endif
};
static struct remappr_rfifo iface_q[IFACE_COUNT];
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
		/* (Re)enable: the disable cancelled any in-flight transfer, so the
		 * buffer is free; reset rather than trust every completion arrived.
		 * k_sem_give clamps at the limit, so a late completion can't
		 * over-count. */
		k_sem_reset(&iface_free[i]);
		k_sem_give(&iface_free[i]);
		atomic_or(&iface_ready_bits, BIT(i));
		if (i == IFACE_KBD) {
			/* HID 1.11 §7.2.6: REPORT protocol after reset/configuration,
			 * whatever a BIOS last set (else NKRO stays 6KRO). */
			atomic_set(&kbd_protocol, HID_PROTOCOL_REPORT);
		}
	} else {
		atomic_and(&iface_ready_bits, ~BIT(i));
	}
}

/* IN transfer completed (or was cancelled): the endpoint released the buffer.
 * Wiring this also makes usbd_hid's submit non-blocking for these ops. */
static void dongle_input_report_done(const struct device *dev,
				     const uint8_t *const report)
{
	ARG_UNUSED(report);
	k_sem_give(&iface_free[iface_of(dev)]);
	/* The receiver loop drains iface_q[] now, not at the next beacon period. */
	remappr_app_loop_wake();
}

static bool iface_ready(enum dongle_iface i)
{
	return (atomic_get(&iface_ready_bits) & BIT(i)) != 0;
}

/* ---- NKRO routing preference (DONGLE.SET_NKRO, §5.9 verb 0x07) --------------- */

/* config_version of the pushed config whose NKRO choice was last applied. A
 * config's choice is applied once, when that config is first committed; a later
 * SET_NKRO then stands until the next config (it is not undone at boot). */
static uint32_t nkro_cfg_ver;

#if defined(CONFIG_SETTINGS)
#define NKRO_SETTINGS_KEY     "remappr/nkro"    /* 1 B: 0 = boot 6KRO, 1 = NKRO */
#define NKRO_CFG_SETTINGS_KEY "remappr/nkrocfg" /* u32: nkro_cfg_ver */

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

static int nkro_cfg_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			    void *cb_arg, void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(nkro_cfg_ver)) {
		(void)read_cb(cb_arg, &nkro_cfg_ver, sizeof(nkro_cfg_ver));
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
		(void)settings_load_subtree_direct(NKRO_CFG_SETTINGS_KEY,
						   nkro_cfg_load_cb, NULL);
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

void remappr_dongle_usb_nkro_from_config(bool enabled, uint32_t cfg_ver)
{
	if (cfg_ver == nkro_cfg_ver) {
		return; /* already applied: a later SET_NKRO stands */
	}
	nkro_cfg_ver = cfg_ver;
#if defined(CONFIG_SETTINGS)
	(void)settings_save_one(NKRO_CFG_SETTINGS_KEY, &nkro_cfg_ver,
				sizeof(nkro_cfg_ver));
#endif
	remappr_dongle_usb_nkro_set(enabled);
}

void remappr_dongle_usb_set_submit_timeout_ms(uint32_t ms)
{
	submit_timeout_ms = ms;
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

static const struct hid_device_ops dongle_hid_ops = {
	.iface_ready = iface_ready_cb,
	.get_report = dongle_get_report,
	.set_report = dongle_set_report,
	.set_idle = dongle_set_idle,
	.get_idle = dongle_get_idle,
	.set_protocol = dongle_set_protocol,
	.output_report = dongle_output_report,
	.input_report_done = dongle_input_report_done,
};

/* Try to put interface @p i's oldest queued report on the wire, waiting up to
 * @p wait for its buffer. @return 0 (sent or nothing queued), -EAGAIN (still
 * queued / interface down), or a submit error (the report stays queued). */
static int iface_flush_one(enum dongle_iface i, k_timeout_t wait)
{
	const struct remappr_rfifo_entry *next = remappr_rfifo_peek(&iface_q[i]);

	if (next == NULL) {
		return 0;
	}
	if (!iface_ready(i)) {
		/* Deconfigured: the host state is gone, a replay would be stale. */
		remappr_rfifo_clear(&iface_q[i]);
		return -EAGAIN;
	}
	if (remappr_usbd_suspended()) {
		/* Host asleep: nothing would read it. Keep the queue (no wait)
		 * and flush it once the bus RESUMEs. */
		return -EAGAIN;
	}
	if (k_sem_take(&iface_free[i], wait) != 0) {
		return -EAGAIN; /* the host has not read the previous report yet */
	}

	memcpy(iface_buf[i], next->data, next->len);

	int err = hid_device_submit_report(iface_dev[i], next->len, iface_buf[i]);

	if (err != 0) {
		k_sem_give(&iface_free[i]); /* nothing went in flight */
		return err;
	}
	remappr_rfifo_pop(&iface_q[i]);
	return 0;
}

/* Queue @p report behind interface @p i's unsent ones and try to send the
 * oldest within the configured submit timeout. */
static int iface_send(enum dongle_iface i, const uint8_t *report, size_t len)
{
	int err = remappr_rfifo_push(&iface_q[i], report, len);

	if (err != 0) {
		return err;
	}
	return iface_flush_one(i, K_MSEC(submit_timeout_ms));
}

/* ---- public API --------------------------------------------------------------- */

void remappr_dongle_usb_flush(void)
{
	for (int i = 0; i < IFACE_COUNT; i++) {
		(void)iface_flush_one((enum dongle_iface)i, K_NO_WAIT);
	}
}

int remappr_dongle_usb_init(void)
{
	nkro_pref_load();

	for (int i = 0; i < IFACE_COUNT; i++) {
		k_sem_init(&iface_free[i], 1, 1); /* buffer free */
	}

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
#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
		[IFACE_GAMEPAD] = {
			DEVICE_DT_GET(DT_NODELABEL(hid_gamepad)),
			gamepad_report_desc, sizeof(gamepad_report_desc),
		},
#endif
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

#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
	/* Boot without the gamepad: a host would list an idle controller with no
	 * joystick around. remappr_dongle_usb_set_gamepad_present() attaches it. */
	gamepad_class = remappr_usbd_class_name(iface_dev[IFACE_GAMEPAD]);
	err = remappr_usbd_defer_class(gamepad_class);
	if (err) {
		/* Keep the old always-on gamepad rather than lose USB. */
		LOG_ERR("Gamepad class defer failed (%d): always on", err);
		gamepad_class = NULL;
		atomic_set(&gamepad_attached, 1);
	}
#endif

	/* Shared bring-up + message handler (subsys/remappr/hid/usbd.c): the same
	 * VBUS enable/disable this file used to carry, plus the bus-SUSPEND latch
	 * the submit path reads (remappr_usbd_suspended). */
	err = remappr_usbd_start();
	if (err) {
		return err;
	}

	LOG_INF("Composite HID up (kbd + nkro + mouse + consumer + system%s)",
		IS_ENABLED(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD) ?
		" + gamepad on demand" : "");
	return 0;
}

BUILD_ASSERT(REMAPPR_HUB_KBD_LEN == REMAPPR_KBD_NKRO_LEN,
	     "the hub's merged keyboard report is the NKRO report, byte for byte");
BUILD_ASSERT(DT_PROP(DT_NODELABEL(hid_nkro), in_report_size) >= REMAPPR_KBD_NKRO_LEN,
	     "hid_nkro in-report-size must hold the NKRO report (modifiers + usages 0..0xA7)");

int remappr_dongle_usb_kbd(const uint8_t nkro[REMAPPR_HUB_KBD_LEN])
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
	static const uint8_t released[REMAPPR_KBD_NKRO_LEN];

	if (last_nkro != -1 && last_nkro != (int)use_nkro) {
		if (use_nkro) {
			(void)iface_send(IFACE_KBD, released, REMAPPR_KBD_BOOT_LEN);
		} else {
			(void)iface_send(IFACE_NKRO, released, REMAPPR_KBD_NKRO_LEN);
		}
	}
	last_nkro = (int)use_nkro;

	if (use_nkro) {
		return iface_send(IFACE_NKRO, nkro, REMAPPR_KBD_NKRO_LEN);
	}

	struct remappr_kbd_state state;
	uint8_t boot[REMAPPR_KBD_BOOT_LEN];

	state.modifiers = nkro[0];
	memcpy(state.bitmap, &nkro[1], REMAPPR_KBD_BITMAP_BYTES);

	len = remappr_kbd_build_boot(&state, boot);

	return iface_send(IFACE_KBD, boot, len);
}

int remappr_dongle_usb_mouse(const struct remappr_radio_mouse *m)
{
	if (!iface_ready(IFACE_MOUSE)) {
		return -EAGAIN;
	}

	/* Motion is relative: deltas fold into an unsent report with the same
	 * buttons; a button change queues behind it so a click is not lost. The
	 * radio payload layout doubles as the report layout. */
	int err = remappr_rfifo_push_mouse(&iface_q[IFACE_MOUSE], m);

	if (err != 0) {
		return err;
	}
	return iface_flush_one(IFACE_MOUSE, K_MSEC(submit_timeout_ms));
}

int remappr_dongle_usb_consumer(uint16_t usage)
{
	uint8_t report[2];

	if (!iface_ready(IFACE_CONSUMER)) {
		return -EAGAIN;
	}

	sys_put_le16(usage, report);
	return iface_send(IFACE_CONSUMER, report, sizeof(report));
}

int remappr_dongle_usb_system(uint8_t usage)
{
	uint8_t report[2];

	if (!iface_ready(IFACE_SYSTEM)) {
		return -EAGAIN;
	}

	sys_put_le16(usage, report);
	return iface_send(IFACE_SYSTEM, report, sizeof(report));
}

#if defined(CONFIG_REMAPPR_DONGLE_HID_GAMEPAD)
void remappr_dongle_usb_set_gamepad_present(bool present)
{
	/* Uptime (ms, never 0) the last joystick went offline; 0 = not pending. */
	static uint32_t absent_since_ms;
	const bool attached = atomic_get(&gamepad_attached) != 0;

	if (present) {
		absent_since_ms = 0U;
	} else if (attached) {
		const uint32_t now = k_uptime_get_32() | 1U;

		if (absent_since_ms == 0U) {
			absent_since_ms = now;
		}
		if (now - absent_since_ms < CONFIG_REMAPPR_DONGLE_GAMEPAD_DETACH_MS) {
			return; /* debounce: an RF dropout must not flap USB */
		}
	}
	/* A re-enumeration would disconnect a sleeping host's port (and may wake
	 * it): wait for RESUME, this is re-evaluated every beacon. */
	if (present == attached || gamepad_class == NULL || remappr_usbd_suspended()) {
		return;
	}

	int err = remappr_usbd_set_class_enabled(gamepad_class, present);

	if (err != 0) {
		LOG_ERR("Gamepad interface %s failed (%d)",
			present ? "attach" : "detach", err);
	}
	atomic_set(&gamepad_attached, present ? 1 : 0);
	absent_since_ms = 0U;
}

int remappr_dongle_usb_gamepad(const uint8_t report[REMAPPR_RADIO_GAMEPAD_PAYLOAD])
{
	if (atomic_get(&gamepad_attached) == 0) {
		return -ENOTCONN; /* interface off the bus: no joystick online */
	}
	if (!iface_ready(IFACE_GAMEPAD)) {
		return -EAGAIN;
	}
	/* Full state: the radio payload is the report, the latest one wins. */
	return iface_send(IFACE_GAMEPAD, report, REMAPPR_RADIO_GAMEPAD_PAYLOAD);
}
#endif
