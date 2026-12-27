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
 * The media and system-control interfaces live here too. A device without the
 * keyboard interface (CONFIG_REMAPPR_HID_AUX) builds only those.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
#include <zephyr/sys/util.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

/* ---- report staging ------------------------------------------------------
 *
 * usbd_hid submits zero-copy: the endpoint reads the staging buffer itself when
 * the host polls, so a buffer must not be rewritten while its transfer is in
 * flight. The default (blocking) submit returns only once the host has read the
 * report, so one buffer per interface is enough. The non-blocking build keeps up
 * to USBD_HID_IN_BUF_COUNT reports in flight, so each interface gets that many
 * slots, used round-robin: a credit (one per in-flight buffer) is taken BEFORE a
 * slot is written, and since completions arrive in submission order, the slot
 * written HID_TX_DEPTH successful submits ago is free again once a credit is
 * held. (A single shared buffer let a queued press be overwritten by the release
 * that followed it, so the host saw the release twice and never the press.)
 */
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
#define HID_TX_DEPTH CONFIG_USBD_HID_IN_BUF_COUNT
#else
#define HID_TX_DEPTH 1
#endif

/* One slot of @p len bytes; udc_buf granularity equals its alignment, so every
 * slot of the ring stays UDC-aligned. */
#define HID_TX_STRIDE(len) ROUND_UP(len, UDC_BUF_GRANULARITY)

struct hid_tx {
	const struct device *dev;
	uint8_t *ring;   /* HID_TX_DEPTH slots of `stride` bytes */
	uint16_t stride;
	uint8_t next;    /* slot the next successful submit uses */
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	/* One credit per in-flight IN buffer (the pool is USBD_HID_IN_BUF_COUNT
	 * deep). Taken before each submit, returned by the interface's
	 * input_report_done when the host drains that report. A host that has
	 * stopped reading exhausts the credits, so the take times out and the
	 * submit returns -EAGAIN instead of Zephyr's K_FOREVER block. */
	struct k_sem *credits;
#endif
};

/* Define the staging ring (+ credits) and the hid_tx for one interface. */
#define HID_TX_DEFINE(name, node, len)                                         \
	UDC_STATIC_BUF_DEFINE(name##_ring, HID_TX_DEPTH * HID_TX_STRIDE(len))  \
	IF_ENABLED(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING,                      \
		   (static K_SEM_DEFINE(name##_credits, HID_TX_DEPTH,          \
					HID_TX_DEPTH);))                       \
	static struct hid_tx name = {                                          \
		.dev = DEVICE_DT_GET(node),                                    \
		.ring = name##_ring,                                           \
		.stride = HID_TX_STRIDE(len),                                  \
		IF_ENABLED(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING,              \
			   (.credits = &name##_credits,))                      \
	}

/* Copy @p len bytes of @p src into the interface's next free slot and submit
 * it. Blocking build: returns once the host has read it. Non-blocking build:
 * waits up to REMAPPR_HID_SUBMIT_TIMEOUT_MS for a credit and returns -EAGAIN on
 * timeout, so the host-link arbiter can fall through to another transport. */
static int hid_tx_submit(struct hid_tx *tx, const uint8_t *src, size_t len)
{
	__ASSERT_NO_MSG(len <= tx->stride);

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (k_sem_take(tx->credits, K_MSEC(CONFIG_REMAPPR_HID_SUBMIT_TIMEOUT_MS)) != 0) {
		return -EAGAIN;
	}
#endif

	uint8_t *slot = &tx->ring[(size_t)tx->next * tx->stride];

	memcpy(slot, src, len);

	int err = hid_device_submit_report(tx->dev, (uint16_t)len, slot);

	if (err) {
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
		k_sem_give(tx->credits); /* nothing was queued — return the credit */
#endif
		return err; /* the slot was not consumed: reuse it next time */
	}
	tx->next = (uint8_t)((tx->next + 1U) % HID_TX_DEPTH);
	return 0;
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
/* Re-arm an interface's credits to the full pool depth on (re)enable: a disable
 * that cancelled in-flight transfers may not have returned every credit, and a
 * leaked credit would permanently shrink the in-flight budget. k_sem_give clamps
 * at the limit, so a late completion after this reset cannot over-count. Every
 * transfer was cancelled with the configuration, so every slot is free too. */
static void hid_credit_reset(struct hid_tx *tx)
{
	k_sem_reset(tx->credits);
	for (unsigned int i = 0; i < HID_TX_DEPTH; i++) {
		k_sem_give(tx->credits);
	}
	tx->next = 0U;
}
#endif

#if defined(CONFIG_REMAPPR_HID)
/*
 * Boot keyboard interface: the fixed 8-byte 6KRO report [mods][reserved][6
 * keys]. Presented in BOTH boot and report protocol so a BIOS/UEFI that reads
 * the endpoint without issuing SET_PROTOCOL(Boot) still gets a parseable report
 * (the boot-menu-typing fix). Shared byte-for-byte with the dongle keyboard
 * interface (see remappr/hid_report_desc.h) so a node-relayed report replays
 * unchanged.
 */
static const uint8_t kbd_report_desc[] = {REMAPPR_HID_KBD_REPORT_DESC};

HID_TX_DEFINE(kbd_tx, DT_NODELABEL(hid_kbd), REMAPPR_KBD_BOOT_LEN);

#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(hid_nkro))
#define REMAPPR_HID_HAVE_NKRO 1

/*
 * NKRO keyboard interface: modifier byte + a 120-bit usage bitmap on its own
 * non-boot interface. Report protocol only; carries full N-key rollover while
 * the boot interface above keeps BIOS/UEFI compatibility. Shared byte-for-byte
 * with the dongle NKRO interface so a node-relayed report replays unchanged.
 */
static const uint8_t nkro_report_desc[] = {REMAPPR_HID_NKRO_REPORT_DESC};

HID_TX_DEFINE(nkro_tx, DT_NODELABEL(hid_nkro), REMAPPR_KBD_NKRO_LEN);
BUILD_ASSERT(DT_PROP(DT_NODELABEL(hid_nkro), in_report_size) >= REMAPPR_KBD_NKRO_LEN,
	     "hid_nkro in-report-size must hold the NKRO report (modifiers + usages 0..0xA7)");
static atomic_t nkro_ready;
#endif /* hid_nkro */
#endif /* CONFIG_REMAPPR_HID */

#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(hid_consumer))
#define REMAPPR_HID_HAVE_CONSUMER 1

/* Consumer control (§5.2 media keys): one 16-bit array slot carrying the active
 * Consumer-page usage (0 = released). Input-only; no boot protocol. Shared
 * byte-for-byte with the dongle's consumer interface (hid_report_desc.h). */
static const uint8_t consumer_report_desc[] = {REMAPPR_HID_CONSUMER_REPORT_DESC};

HID_TX_DEFINE(consumer_tx, DT_NODELABEL(hid_consumer), 2U);
static atomic_t consumer_ready;
#endif /* hid_consumer */

#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(hid_sysctrl))
#define REMAPPR_HID_HAVE_SYSCTRL 1

/* System control (§5.2 power/sleep/wake): one 16-bit array slot carrying the
 * active Generic-Desktop System Control usage (0 = released). Input-only; no boot
 * protocol. Shared byte-for-byte with the dongle's system interface
 * (hid_report_desc.h). */
static const uint8_t sysctrl_report_desc[] = {REMAPPR_HID_SYSTEM_REPORT_DESC};

HID_TX_DEFINE(sysctrl_tx, DT_NODELABEL(hid_sysctrl), 2U);
static atomic_t sysctrl_ready;
#endif /* hid_sysctrl */

#if defined(CONFIG_REMAPPR_HID)
static atomic_t iface_ready;
static atomic_t protocol = ATOMIC_INIT(HID_PROTOCOL_REPORT);
/* 6KRO by default: keystrokes go out the boot keyboard interface (the fixed
 * 8-byte report), so a BIOS/UEFI that reads the boot endpoint in report-default
 * WITHOUT issuing SET_PROTOCOL(Boot) still types — the boot-menu fix. The &nkro
 * verb (§5.2-I) enables N-key rollover in-OS, which routes keystrokes to the
 * separate NKRO interface. Matches the reference keyboard's out-of-box 6KRO. */
static atomic_t nkro_enabled = ATOMIC_INIT(0);

/* Keyboard state, owned by the caller's thread (single writer). */
static struct remappr_kbd_state kbd_state;

#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE)
/* The host LED byte arrives on the USB stack's thread (SET_REPORT / the OUT
 * report). Publishing it floods a node-bus CONTROL verb and runs the local
 * host-state handlers — work that does not belong on that small thread or in
 * the stack's request path. Latch the byte here and publish it from the system
 * workqueue; only the latest value matters (it is state, not an event). */
static atomic_t host_leds;

static void led_publish_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)remappr_hid_state_publish_leds((uint8_t)atomic_get(&host_leds));
}

static K_WORK_DEFINE(led_work, led_publish_fn);
#endif

static void kbd_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	LOG_INF("HID interface %s", ready ? "ready" : "not ready");
	atomic_set(&iface_ready, ready ? 1 : 0);
	if (ready) {
		/* HID 1.11 §7.2.6: a device comes up in REPORT protocol after reset /
		 * configuration. Without this a host that left us in BOOT (a BIOS)
		 * kept us there across re-enumeration, so NKRO ran as 6KRO until a
		 * power cycle. */
		atomic_set(&protocol, HID_PROTOCOL_REPORT);
	}
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (ready) {
		hid_credit_reset(&kbd_tx);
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
	k_sem_give(kbd_tx.credits);
}
#endif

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
		atomic_set(&host_leds, buf[0]);
		(void)k_work_submit(&led_work);
#endif
	}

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

static const struct hid_device_ops kbd_ops = {
	.iface_ready = kbd_iface_ready,
	.get_report = remappr_usbd_hid_get_report_nop,
	.set_report = kbd_set_report,
	.set_idle = remappr_usbd_hid_set_idle_nop,
	.get_idle = remappr_usbd_hid_get_idle_nop,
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
		hid_credit_reset(&nkro_tx);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static void nkro_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(nkro_tx.credits);
}
#endif

/* Non-boot interface: it never negotiates boot protocol, so it reuses the
 * harmless report/idle stubs and needs no set_protocol (the boot keyboard
 * interface owns the report/boot decision). */
static const struct hid_device_ops nkro_ops = {
	.iface_ready = nkro_iface_ready,
	.get_report = remappr_usbd_hid_get_report_nop,
	.set_report = kbd_set_report,
	.set_idle = remappr_usbd_hid_set_idle_nop,
	.get_idle = remappr_usbd_hid_get_idle_nop,
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	.input_report_done = nkro_report_done,
#endif
};
#endif /* REMAPPR_HID_HAVE_NKRO */

#define AUX_SET_REPORT kbd_set_report
#else
#define AUX_SET_REPORT NULL /* input only: no host LEDs without a keyboard */
#endif /* CONFIG_REMAPPR_HID */

#if defined(REMAPPR_HID_HAVE_CONSUMER)
static void consumer_iface_ready(const struct device *dev, const bool ready)
{
	ARG_UNUSED(dev);
	atomic_set(&consumer_ready, ready ? 1 : 0);
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	if (ready) {
		hid_credit_reset(&consumer_tx);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static void consumer_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(consumer_tx.credits);
}
#endif

/* Input-only interface: reuse the harmless report/idle stubs; it has no boot
 * protocol so set_protocol is never targeted at it. */
static const struct hid_device_ops consumer_ops = {
	.iface_ready = consumer_iface_ready,
	.get_report = remappr_usbd_hid_get_report_nop,
	.set_report = AUX_SET_REPORT,
	.set_idle = remappr_usbd_hid_set_idle_nop,
	.get_idle = remappr_usbd_hid_get_idle_nop,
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
		hid_credit_reset(&sysctrl_tx);
	}
#endif
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
static void sysctrl_report_done(const struct device *dev, const uint8_t *buf)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(buf);
	k_sem_give(sysctrl_tx.credits);
}
#endif

/* Input-only interface: reuse the harmless report/idle stubs; it has no boot
 * protocol so set_protocol is never targeted at it. */
static const struct hid_device_ops sysctrl_ops = {
	.iface_ready = sysctrl_iface_ready,
	.get_report = remappr_usbd_hid_get_report_nop,
	.set_report = AUX_SET_REPORT,
	.set_idle = remappr_usbd_hid_set_idle_nop,
	.get_idle = remappr_usbd_hid_get_idle_nop,
#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
	.input_report_done = sysctrl_report_done,
#endif
};
#endif /* REMAPPR_HID_HAVE_SYSCTRL */

#if defined(CONFIG_REMAPPR_HID)
bool remappr_hid_ready(void)
{
	/* remappr_usbd_suspended(): a no-VBUS controller reports a cable pull only
	 * as SUSPEND, so the node's host-link arbitration can fall through to the
	 * 2.4 GHz dongle / BLE. */
	return atomic_get(&iface_ready) != 0 && remappr_usbd_reachable();
}

void remappr_hid_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd_state, usage, pressed);
}

void remappr_hid_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&kbd_state, modifiers);
}

void remappr_hid_set_state(const struct remappr_kbd_state *state)
{
	kbd_state = *state;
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
	if (remappr_usbd_suspended()) {
		/* The host sleeps with remote wakeup armed: wake it; the arbiter
		 * re-drives this state once the bus resumes. */
		(void)remappr_usbd_wakeup();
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
		static const uint8_t released[REMAPPR_KBD_NKRO_LEN]; /* every key up */

		if (want_boot) {
			(void)hid_tx_submit(&nkro_tx, released, REMAPPR_KBD_NKRO_LEN);
		} else {
			(void)hid_tx_submit(&kbd_tx, released, REMAPPR_KBD_BOOT_LEN);
		}
	}
	last_boot = want_boot;

	if (!want_boot) {
		uint8_t nkro[REMAPPR_KBD_NKRO_LEN];
		size_t nlen = remappr_kbd_build_nkro(&kbd_state, nkro);

		return hid_tx_submit(&nkro_tx, nkro, nlen);
	}
#endif /* REMAPPR_HID_HAVE_NKRO */

	uint8_t boot[REMAPPR_KBD_BOOT_LEN];
	size_t len = remappr_kbd_build_boot(&kbd_state, boot);

	return hid_tx_submit(&kbd_tx, boot, len);
}
#endif /* CONFIG_REMAPPR_HID */

int remappr_hid_consumer(uint16_t usage)
{
#if defined(REMAPPR_HID_HAVE_CONSUMER)
	uint8_t rep[2];

	if (atomic_get(&consumer_ready) == 0) {
		return -EAGAIN;
	}
	if (remappr_usbd_suspended()) {
		(void)remappr_usbd_wakeup();
		return -EAGAIN; /* owed and retried by the arbiter after resume */
	}

	/* Full-state: `usage` on press, 0 on release (one usage at a time). */
	sys_put_le16(usage, rep);
	return hid_tx_submit(&consumer_tx, rep, sizeof(rep));
#else
	ARG_UNUSED(usage);
	return -ENODEV; /* board declares no consumer interface */
#endif
}

int remappr_hid_sysctrl(uint16_t usage)
{
#if defined(REMAPPR_HID_HAVE_SYSCTRL)
	uint8_t rep[2];

	if (atomic_get(&sysctrl_ready) == 0) {
		return -EAGAIN;
	}
	if (remappr_usbd_suspended()) {
		(void)remappr_usbd_wakeup();
		return -EAGAIN;
	}

	/* Full-state: `usage` on press, 0 on release (one usage at a time). */
	sys_put_le16(usage, rep);
	return hid_tx_submit(&sysctrl_tx, rep, sizeof(rep));
#else
	ARG_UNUSED(usage);
	return -ENODEV; /* board declares no system-control interface */
#endif
}

/* Register one interface's report descriptor + ops on the shared usbd device. */
static int hid_iface_register(const struct device *dev, const char *what,
			      const uint8_t *desc, size_t desc_len,
			      const struct hid_device_ops *ops)
{
	int err;

	if (!device_is_ready(dev)) {
		LOG_ERR("%s HID device not ready", what);
		return -ENODEV;
	}
	err = hid_device_register(dev, desc, (uint16_t)desc_len, ops);
	if (err) {
		LOG_ERR("Failed to register %s HID (%d)", what, err);
	}
	return err;
}

/* Register the media and system-control interfaces this board enables. */
static int aux_register(void)
{
	int err = 0;

#if defined(REMAPPR_HID_HAVE_CONSUMER)
	err = hid_iface_register(consumer_tx.dev, "Consumer", consumer_report_desc,
				 sizeof(consumer_report_desc), &consumer_ops);
	if (err) {
		return err;
	}
#endif /* REMAPPR_HID_HAVE_CONSUMER */

#if defined(REMAPPR_HID_HAVE_SYSCTRL)
	err = hid_iface_register(sysctrl_tx.dev, "System-control",
				 sysctrl_report_desc, sizeof(sysctrl_report_desc),
				 &sysctrl_ops);
#endif /* REMAPPR_HID_HAVE_SYSCTRL */
	return err;
}

#if defined(CONFIG_REMAPPR_HID_AUX)
int remappr_hid_aux_register(void)
{
	return aux_register();
}
#else
int remappr_hid_init(void)
{
	int err;

	/* DT_NODELABEL (not DEVICE_DT_GET_ONE): the control transport adds a second
	 * zephyr,hid-device (hid_ctrl), so the keyboard is selected by label. Every
	 * interface registers on the same usbd device before it is enabled below
	 * (the shared core enumerates every registered HID). */
	err = hid_iface_register(kbd_tx.dev, "Keyboard", kbd_report_desc,
				 sizeof(kbd_report_desc), &kbd_ops);
	if (err) {
		return err;
	}

#if defined(REMAPPR_HID_HAVE_NKRO)
	err = hid_iface_register(nkro_tx.dev, "NKRO", nkro_report_desc,
				 sizeof(nkro_report_desc), &nkro_ops);
	if (err) {
		return err;
	}
#endif /* REMAPPR_HID_HAVE_NKRO */

	err = aux_register();
	if (err) {
		return err;
	}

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

	err = remappr_usbd_start();
	if (err) {
		return err;
	}

	LOG_INF("Remappr HID keyboard initialized (boot 6KRO + NKRO)");
	return 0;
}
#endif /* CONFIG_REMAPPR_HID_AUX */
