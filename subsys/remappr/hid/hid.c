/*
 * Remappr HID keyboard interface — boot 6KRO + NKRO report path.
 *
 * Owns the keyboard state (modifier byte + a 120-bit NKRO bitmap). Two USB HID
 * interfaces carry it: a boot keyboard interface that always sends the fixed
 * 8-byte 6KRO report [mods][reserved][6 keys] (so a BIOS/UEFI can parse it even
 * without SET_PROTOCOL(Boot) — the boot-menu-typing fix), and a separate
 * non-boot NKRO interface that carries the full 120-bit bitmap in report
 * protocol. A keystroke is routed to exactly one of them; the boot interface is
 * selected by its boot subclass (protocol-code = "keyboard" in devicetree).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/usbd.h>

#include <string.h>

#include <remappr/hid.h>
#include <remappr/hid_report.h>
#include <remappr/hid_report_desc.h>
#if defined(CONFIG_REMAPPR_HID_MOUSE)
#include <remappr/hid_mouse.h> /* composite pointer interface (register-only) */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE)
#include <remappr/hid_state.h>
#endif

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

/*
 * Boot keyboard interface: the fixed 8-byte 6KRO report [mods][reserved][6
 * keys]. Presented in BOTH boot and report protocol so a BIOS/UEFI that reads
 * the endpoint without issuing SET_PROTOCOL(Boot) still gets a parseable report
 * (the boot-menu-typing fix). Shared byte-for-byte with the dongle keyboard
 * interface (see remappr/hid_report_desc.h) so a node-relayed report replays
 * unchanged.
 */
static const uint8_t kbd_report_desc[] = {REMAPPR_HID_KBD_REPORT_DESC};

UDC_STATIC_BUF_DEFINE(report_buf, REMAPPR_KBD_BOOT_LEN);

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
/* One credit per in-flight IN buffer (the pool is USBD_HID_IN_BUF_COUNT deep).
 * Taken before each submit, returned by kbd_report_done() when the host drains
 * that report. A host that has stopped reading exhausts the credits, so the take
 * times out and the submit returns -EAGAIN instead of Zephyr's K_FOREVER block. */
static K_SEM_DEFINE(kbd_credits, CONFIG_USBD_HID_IN_BUF_COUNT,
		    CONFIG_USBD_HID_IN_BUF_COUNT);
#endif

#if DT_NODE_EXISTS(DT_NODELABEL(hid_nkro))
#define REMAPPR_HID_HAVE_NKRO 1

/*
 * NKRO keyboard interface: modifier byte + a 120-bit usage bitmap on its own
 * non-boot interface. Report protocol only; carries full N-key rollover while
 * the boot interface above keeps BIOS/UEFI compatibility. Shared byte-for-byte
 * with the dongle NKRO interface so a node-relayed report replays unchanged.
 */
static const uint8_t nkro_report_desc[] = {REMAPPR_HID_NKRO_REPORT_DESC};

UDC_STATIC_BUF_DEFINE(nkro_buf, REMAPPR_KBD_NKRO_LEN);
static const struct device *nkro_dev;
static atomic_t nkro_ready;
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static K_SEM_DEFINE(nkro_credits, CONFIG_USBD_HID_IN_BUF_COUNT,
		    CONFIG_USBD_HID_IN_BUF_COUNT);
#endif
#endif /* hid_nkro */

#if DT_NODE_EXISTS(DT_NODELABEL(hid_consumer))
#define REMAPPR_HID_HAVE_CONSUMER 1

/* Consumer control (§5.2 media keys): one 16-bit array slot carrying the active
 * Consumer-page usage (0 = released). Input-only; no boot protocol. Shared
 * byte-for-byte with the dongle's consumer interface (hid_report_desc.h). */
static const uint8_t consumer_report_desc[] = {REMAPPR_HID_CONSUMER_REPORT_DESC};

UDC_STATIC_BUF_DEFINE(consumer_buf, 2);
static const struct device *consumer_dev;
static atomic_t consumer_ready;
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static K_SEM_DEFINE(consumer_credits, CONFIG_USBD_HID_IN_BUF_COUNT,
		    CONFIG_USBD_HID_IN_BUF_COUNT);
#endif
#endif /* hid_consumer */

#if DT_NODE_EXISTS(DT_NODELABEL(hid_sysctrl))
#define REMAPPR_HID_HAVE_SYSCTRL 1

/* System control (§5.2 power/sleep/wake): one 16-bit array slot carrying the
 * active Generic-Desktop System Control usage (0 = released). Input-only; no boot
 * protocol. Shared byte-for-byte with the dongle's system interface
 * (hid_report_desc.h). */
static const uint8_t sysctrl_report_desc[] = {REMAPPR_HID_SYSTEM_REPORT_DESC};

UDC_STATIC_BUF_DEFINE(sysctrl_buf, 2);
static const struct device *sysctrl_dev;
static atomic_t sysctrl_ready;
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static K_SEM_DEFINE(sysctrl_credits, CONFIG_USBD_HID_IN_BUF_COUNT,
		    CONFIG_USBD_HID_IN_BUF_COUNT);
#endif
#endif /* hid_sysctrl */

static const struct device *hid_dev;
static struct usbd_context *usbd_ctx;
static atomic_t iface_ready;
/* Bus-suspend latch: a controller with no VBUS sensing (STM32 OTG on the
 * Nucleo) never reports a cable pull as VBUS_REMOVED — the bus just goes
 * idle and the only signal is SUSPEND, while the interface stays
 * "configured". Latch it so remappr_hid_ready() reads false and the node's
 * host-link arbitration can fall through to the 2.4 GHz dongle / BLE. */
static atomic_t bus_suspended;
static atomic_t protocol = ATOMIC_INIT(HID_PROTOCOL_REPORT);
/* 6KRO by default: keystrokes go out the boot keyboard interface (the fixed
 * 8-byte report), so a BIOS/UEFI that reads the boot endpoint in report-default
 * WITHOUT issuing SET_PROTOCOL(Boot) still types — the boot-menu fix. The &nkro
 * verb (§5.2-I) enables N-key rollover in-OS, which routes keystrokes to the
 * separate NKRO interface. Matches the reference keyboard's out-of-box 6KRO. */
static atomic_t nkro_enabled = ATOMIC_INIT(0);

/* Keyboard state, owned by the caller's thread (single writer). */
static struct remappr_kbd_state kbd_state;

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
/* Re-arm an interface's credits to the full pool depth on (re)enable: a disable
 * that cancelled in-flight transfers may not have returned every credit, and a
 * leaked credit would permanently shrink the in-flight budget. k_sem_give clamps
 * at the limit, so a late completion after this reset cannot over-count. */
static void hid_credit_reset(struct k_sem *credits)
{
	k_sem_reset(credits);
	for (unsigned int i = 0; i < CONFIG_USBD_HID_IN_BUF_COUNT; i++) {
		k_sem_give(credits);
	}
}

/* Credit-metered, non-blocking submit. Waits up to REMAPPR_HID_SUBMIT_TIMEOUT_MS
 * for a prior report to be drained by the host; on timeout it returns -EAGAIN
 * (rather than the ops carrying no input_report_done and blocking K_FOREVER in
 * usbd_hid), so the host-link arbiter can fall through to another transport. */
static int hid_submit_metered(const struct device *dev, struct k_sem *credits,
			      size_t len, const uint8_t *buf)
{
	int err;

	if (k_sem_take(credits, K_MSEC(CONFIG_REMAPPR_HID_SUBMIT_TIMEOUT_MS)) != 0) {
		return -EAGAIN;
	}
	err = hid_device_submit_report(dev, len, buf);
	if (err) {
		k_sem_give(credits); /* nothing was queued — return the credit */
	}
	return err;
}

#define HID_SUBMIT(dev, credits, len, buf)                                     \
	hid_submit_metered((dev), &(credits), (len), (buf))
#else
#define HID_SUBMIT(dev, credits, len, buf)                                     \
	hid_device_submit_report((dev), (len), (buf))
#endif /* CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING */

static void kbd_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("HID interface %s", ready ? "ready" : "not ready");
	atomic_set(&iface_ready, ready ? 1 : 0);
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (ready) {
		hid_credit_reset(&kbd_credits);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
/* IN-transfer completion: the host drained a report, so return its credit.
 * Wiring this callback also makes usbd_hid's submit non-blocking (it no longer
 * waits K_FOREVER on its internal in_sem for these ops). */
static void kbd_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(&kbd_credits);
}
#endif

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

	/* LED OUTPUT report (NumLock/CapsLock/ScrollLock). §5.4: publish it onto
	 * the downstream host-state plane so a follower can mirror the LED; a build
	 * without REMAPPR_HID_STATE keeps the log-only behavior. */
	if (len >= 1) {
		LOG_DBG("Host LED state 0x%02x", buf[0]);
#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE)
		(void)remappr_hid_state_publish_leds(buf[0]);
#endif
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
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	.input_report_done = kbd_report_done,
#endif
};

#if defined(REMAPPR_HID_HAVE_NKRO)
static void nkro_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	atomic_set(&nkro_ready, ready ? 1 : 0);
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (ready) {
		hid_credit_reset(&nkro_credits);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static void nkro_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(&nkro_credits);
}
#endif

/* Non-boot interface: it never negotiates boot protocol, so it reuses the
 * harmless keyboard report/idle stubs and needs no set_protocol (the boot
 * keyboard interface owns the report/boot decision). */
static struct hid_device_ops nkro_ops = {
	.iface_ready = nkro_iface_ready,
	.get_report = kbd_get_report,
	.set_report = kbd_set_report,
	.set_idle = kbd_set_idle,
	.get_idle = kbd_get_idle,
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	.input_report_done = nkro_report_done,
#endif
};
#endif /* REMAPPR_HID_HAVE_NKRO */

#if defined(REMAPPR_HID_HAVE_CONSUMER)
static void consumer_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	atomic_set(&consumer_ready, ready ? 1 : 0);
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (ready) {
		hid_credit_reset(&consumer_credits);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static void consumer_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(&consumer_credits);
}
#endif

/* Input-only interface: reuse the harmless keyboard report/idle stubs; it has no
 * boot protocol so set_protocol is never targeted at it. */
static struct hid_device_ops consumer_ops = {
	.iface_ready = consumer_iface_ready,
	.get_report = kbd_get_report,
	.set_report = kbd_set_report,
	.set_idle = kbd_set_idle,
	.get_idle = kbd_get_idle,
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	.input_report_done = consumer_report_done,
#endif
};
#endif /* REMAPPR_HID_HAVE_CONSUMER */

#if defined(REMAPPR_HID_HAVE_SYSCTRL)
static void sysctrl_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	atomic_set(&sysctrl_ready, ready ? 1 : 0);
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (ready) {
		hid_credit_reset(&sysctrl_credits);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static void sysctrl_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(&sysctrl_credits);
}
#endif

/* Input-only interface: reuse the harmless keyboard report/idle stubs; it has no
 * boot protocol so set_protocol is never targeted at it. */
static struct hid_device_ops sysctrl_ops = {
	.iface_ready = sysctrl_iface_ready,
	.get_report = kbd_get_report,
	.set_report = kbd_set_report,
	.set_idle = kbd_set_idle,
	.get_idle = kbd_get_idle,
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	.input_report_done = sysctrl_report_done,
#endif
};
#endif /* REMAPPR_HID_HAVE_SYSCTRL */

static void usbd_msg_cb(struct usbd_context *const ctx,
			const struct usbd_msg *const msg)
{
	LOG_DBG("USBD message: %s", usbd_msg_type_string(msg->type));

	switch (msg->type) {
	case USBD_MSG_SUSPEND:
		atomic_set(&bus_suspended, 1);
		break;
	case USBD_MSG_RESUME:
	case USBD_MSG_RESET:
		atomic_set(&bus_suspended, 0);
		break;
	default:
		break;
	}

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
	return atomic_get(&iface_ready) != 0 && atomic_get(&bus_suspended) == 0;
}

void remappr_hid_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_hid_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

void remappr_hid_set_nkro(bool enabled)
{
	atomic_set(&nkro_enabled, enabled ? 1 : 0);
	LOG_INF("NKRO %s", enabled ? "enabled" : "disabled (6KRO compat)");
}

bool remappr_hid_nkro_enabled(void)
{
	return atomic_get(&nkro_enabled) != 0;
}

int remappr_hid_submit(void)
{
	if (!remappr_hid_ready()) {
		return -EAGAIN;
	}

	/*
	 * Route the keystroke to exactly ONE interface. The NKRO interface carries
	 * it when the host is in report protocol and NKRO is enabled; otherwise the
	 * boot 6KRO interface does (a BIOS/UEFI can always parse the 8-byte boot
	 * report). Sending on only one interface avoids the host registering the
	 * key twice; on a mode switch we release the interface we are leaving so it
	 * holds no stale keys.
	 */
#if defined(REMAPPR_HID_HAVE_NKRO)
	int want_boot = 1;

	if (atomic_get(&protocol) == HID_PROTOCOL_REPORT &&
	    atomic_get(&nkro_enabled) != 0 && atomic_get(&nkro_ready) != 0) {
		want_boot = 0;
	}

	static int last_boot = -1; /* -1 = nothing sent yet (both interfaces idle) */

	if (last_boot != -1 && last_boot != want_boot) {
		if (want_boot) {
			memset(nkro_buf, 0, REMAPPR_KBD_NKRO_LEN);
			(void)HID_SUBMIT(nkro_dev, nkro_credits,
					 REMAPPR_KBD_NKRO_LEN, nkro_buf);
		} else {
			memset(report_buf, 0, REMAPPR_KBD_BOOT_LEN);
			(void)HID_SUBMIT(hid_dev, kbd_credits,
					 REMAPPR_KBD_BOOT_LEN, report_buf);
		}
	}
	last_boot = want_boot;

	if (!want_boot) {
		size_t nlen = remappr_kbd_build_nkro(&kbd_state, nkro_buf);

		return HID_SUBMIT(nkro_dev, nkro_credits, nlen, nkro_buf);
	}
#endif /* REMAPPR_HID_HAVE_NKRO */

	size_t len = remappr_kbd_build_boot(&kbd_state, report_buf);

	return HID_SUBMIT(hid_dev, kbd_credits, len, report_buf);
}

int remappr_hid_consumer(uint16_t usage)
{
#if defined(REMAPPR_HID_HAVE_CONSUMER)
	if (atomic_get(&consumer_ready) == 0) {
		return -EAGAIN;
	}

	/* Full-state: `usage` on press, 0 on release (one usage at a time). */
	sys_put_le16(usage, consumer_buf);
	return HID_SUBMIT(consumer_dev, consumer_credits, 2U, consumer_buf);
#else
	ARG_UNUSED(usage);
	return -ENODEV; /* board declares no consumer interface */
#endif
}

int remappr_hid_sysctrl(uint16_t usage)
{
#if defined(REMAPPR_HID_HAVE_SYSCTRL)
	if (atomic_get(&sysctrl_ready) == 0) {
		return -EAGAIN;
	}

	/* Full-state: `usage` on press, 0 on release (one usage at a time). */
	sys_put_le16(usage, sysctrl_buf);
	return HID_SUBMIT(sysctrl_dev, sysctrl_credits, 2U, sysctrl_buf);
#else
	ARG_UNUSED(usage);
	return -ENODEV; /* board declares no system-control interface */
#endif
}

int remappr_hid_init(void)
{
	int err;

	/* DT_NODELABEL (not DEVICE_DT_GET_ONE): the control transport adds a second
	 * zephyr,hid-device (hid_ctrl), so the keyboard is selected by label. */
	hid_dev = DEVICE_DT_GET(DT_NODELABEL(hid_kbd));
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

#if defined(REMAPPR_HID_HAVE_NKRO)
	/* Register the NKRO interface on the same usbd device, before it is enabled
	 * below (the shared core enumerates every registered HID). */
	nkro_dev = DEVICE_DT_GET(DT_NODELABEL(hid_nkro));
	if (!device_is_ready(nkro_dev)) {
		LOG_ERR("NKRO HID device not ready");
		return -ENODEV;
	}
	err = hid_device_register(nkro_dev, nkro_report_desc,
				  sizeof(nkro_report_desc), &nkro_ops);
	if (err) {
		LOG_ERR("Failed to register NKRO HID (%d)", err);
		return err;
	}
#endif /* REMAPPR_HID_HAVE_NKRO */

#if defined(REMAPPR_HID_HAVE_CONSUMER)
	/* Register the consumer-control interface on the same usbd device, before
	 * it is enabled below (the shared core enumerates every registered HID). */
	consumer_dev = DEVICE_DT_GET(DT_NODELABEL(hid_consumer));
	if (!device_is_ready(consumer_dev)) {
		LOG_ERR("Consumer HID device not ready");
		return -ENODEV;
	}
	err = hid_device_register(consumer_dev, consumer_report_desc,
				  sizeof(consumer_report_desc), &consumer_ops);
	if (err) {
		LOG_ERR("Failed to register consumer HID (%d)", err);
		return err;
	}
#endif /* REMAPPR_HID_HAVE_CONSUMER */

#if defined(REMAPPR_HID_HAVE_SYSCTRL)
	/* Register the system-control interface on the same usbd device, before
	 * it is enabled below (the shared core enumerates every registered HID). */
	sysctrl_dev = DEVICE_DT_GET(DT_NODELABEL(hid_sysctrl));
	if (!device_is_ready(sysctrl_dev)) {
		LOG_ERR("System-control HID device not ready");
		return -ENODEV;
	}
	err = hid_device_register(sysctrl_dev, sysctrl_report_desc,
				  sizeof(sysctrl_report_desc), &sysctrl_ops);
	if (err) {
		LOG_ERR("Failed to register system-control HID (%d)", err);
		return err;
	}
#endif /* REMAPPR_HID_HAVE_SYSCTRL */

#if defined(CONFIG_REMAPPR_HID_MOUSE)
	/* Pointer interface on the SAME usbd device (a keyboard that binds mouse
	 * actions needs both). Register-only: the stack must be enabled exactly
	 * once, after every interface is registered, which happens below. */
	err = remappr_hid_mouse_register();
	if (err) {
		LOG_ERR("Failed to register mouse HID (%d)", err);
		return err;
	}
#endif /* CONFIG_REMAPPR_HID_MOUSE */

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
