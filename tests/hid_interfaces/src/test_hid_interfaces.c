/*
 * USB HID interfaces a board turns off in devicetree (status = "disabled"):
 * what still reaches the host, through the real host-link arbiter and the real
 * keyboard interface (subsys/remappr/hid/hid.c) over stubbed HID devices. The
 * same cases run with every interface on and with NKRO, or media and system
 * control, or all three off, and on a mouse with media keys but no keyboard
 * interface (testcase.yaml).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/ztest.h>

#include <remappr/function.h>
#include <remappr/hid.h>
#include <remappr/hid_mouse.h>
#include <remappr/host_link.h>
#include <remappr/usbd.h>

LOG_MODULE_REGISTER(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

#define HAVE_KEYBOARD IS_ENABLED(CONFIG_REMAPPR_HID)
#define HAVE_NKRO     DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(hid_nkro))
#define HAVE_CONSUMER DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(hid_consumer))
#define HAVE_SYSCTRL  DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(hid_sysctrl))

/* ---- the USB stack: a device per interface that is on ----------------------- */

#define DT_DRV_COMPAT zephyr_hid_device
#define HID_DEV(n)                                                                                 \
	DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                              \
			      CONFIG_KERNEL_INIT_PRIORITY_DEVICE, NULL);
DT_INST_FOREACH_STATUS_OKAY(HID_DEV)

static const struct device *devs[8];
static const struct hid_device_ops *dev_ops[8];
static size_t dev_count;

static struct {
	const char *iface; /* the devicetree label */
	uint8_t data[REMAPPR_KBD_NKRO_LEN];
	size_t len;
} sent[8];
static size_t sent_count;

int hid_device_register(const struct device *dev, const uint8_t *const rdesc, const uint16_t rsize,
			const struct hid_device_ops *const ops)
{
	ARG_UNUSED(rdesc);
	ARG_UNUSED(rsize);
	devs[dev_count] = dev;
	dev_ops[dev_count++] = ops;
	return 0;
}

static bool suspended;
static bool reachable = true;
static unsigned int wakeups;
static bool reading = true; /* the host polls the interfaces */

static void host_read(const struct device *dev)
{
	for (size_t i = 0; i < dev_count; i++) {
		if (devs[i] == dev && dev_ops[i]->input_report_done != NULL) {
			dev_ops[i]->input_report_done(dev, NULL);
		}
	}
}

int hid_device_submit_report(const struct device *dev, const uint16_t size,
			     const uint8_t *const report)
{
	zassert_true(sent_count < ARRAY_SIZE(sent));
	sent[sent_count].iface = dev->name;
	sent[sent_count].len = size;
	memcpy(sent[sent_count++].data, report, size);
	if (reading) {
		host_read(dev);
	}
	return 0;
}

int remappr_usbd_start(void)
{
	return 0;
}

bool remappr_usbd_suspended(void)
{
	return suspended;
}

bool remappr_usbd_reachable(void)
{
	return reachable;
}

int remappr_usbd_wakeup(void)
{
	wakeups++;
	return 0;
}

#if defined(CONFIG_REMAPPR_HID_AUX)
/* The pointer whose sink the media keys ride. */
bool remappr_hid_mouse_ready(void)
{
	return remappr_usbd_reachable();
}

int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m)
{
	ARG_UNUSED(m);
	return 0;
}
#endif

int remappr_usbd_hid_get_report_nop(const struct device *dev, uint8_t type, uint8_t id,
				    uint16_t len, uint8_t *buf)
{
	return 0;
}

void remappr_usbd_hid_set_idle_nop(const struct device *dev, uint8_t id, uint32_t duration)
{
}

uint32_t remappr_usbd_hid_get_idle_nop(const struct device *dev, uint8_t id)
{
	return 0U;
}

/* ---- what the host reads ----------------------------------------------------- */

static void expect(size_t i, const char *iface, const uint8_t *data, size_t len)
{
	zassert_true(i < sent_count, "report %zu was not sent", i);
	zassert_str_equal(sent[i].iface, iface);
	zassert_equal(sent[i].len, len);
	zassert_mem_equal(sent[i].data, data, len);
}

/* Nothing is owed to the host: no report waits to be sent again. */
static void expect_settled(size_t count)
{
	zassert_equal(sent_count, count, "%zu reports", sent_count);
	k_msleep(50);
	zassert_false(remappr_host_link_replay_due());
}

static void press(struct remappr_kbd_state *st, uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(st, usage, pressed);
	zassert_ok(remappr_host_link_submit(st));
}

ZTEST(hid_interfaces, test_only_enabled_interfaces_register)
{
	zassert_equal(dev_count, HAVE_KEYBOARD + HAVE_NKRO + HAVE_CONSUMER + HAVE_SYSCTRL);
	zassert_true(remappr_host_link_own_ready());
	zassert_equal(REMAPPR_FUNCTION_BITS, (HAVE_KEYBOARD ? REMAPPR_FN_KBD : REMAPPR_FN_POINTER) |
						     (HAVE_CONSUMER ? REMAPPR_FN_CONSUMER : 0U) |
						     (HAVE_SYSCTRL ? REMAPPR_FN_SYSCTRL : 0U));
}

#if defined(CONFIG_REMAPPR_HID)
ZTEST(hid_interfaces, test_6kro_uses_the_boot_keyboard)
{
	struct remappr_kbd_state st = {0};

	press(&st, 0x04, true);
	press(&st, 0x04, false);
	expect(0, "Remappr Keyboard", (const uint8_t[8]){0, 0, 0x04}, 8);
	expect(1, "Remappr Keyboard", (const uint8_t[8]){0}, 8);
	expect_settled(2);
}

/* With NKRO on and its interface off, keys stay on the boot keyboard: six at
 * once, and rollover (all 0x01) while a seventh is held. */
ZTEST(hid_interfaces, test_nkro_falls_back_to_the_boot_keyboard)
{
	struct remappr_kbd_state st = {0};

	remappr_hid_set_nkro(true);
	zassert_ok(remappr_host_link_submit(&st)); /* the interface left is released first */
	sent_count = 0U;
	for (uint8_t usage = 0x04; usage < 0x04 + 7; usage++) {
		remappr_kbd_set_key(&st, usage, true);
	}
	zassert_ok(remappr_host_link_submit(&st));
	press(&st, 0x04, false);
	if (HAVE_NKRO) {
		expect(0, "Remappr Keyboard NKRO",
		       (const uint8_t[REMAPPR_KBD_NKRO_LEN]){0, 0xF0, 0x07}, REMAPPR_KBD_NKRO_LEN);
		expect(1, "Remappr Keyboard NKRO",
		       (const uint8_t[REMAPPR_KBD_NKRO_LEN]){0, 0xE0, 0x07}, REMAPPR_KBD_NKRO_LEN);
	} else {
		expect(0, "Remappr Keyboard", (const uint8_t[8]){0, 0, 1, 1, 1, 1, 1, 1}, 8);
		expect(1, "Remappr Keyboard", (const uint8_t[8]){0, 0, 5, 6, 7, 8, 9, 10}, 8);
	}
	expect_settled(2);
}

#else
/* The engine reports "every key up" on each new config: dropped, not owed. */
ZTEST(hid_interfaces, test_keyboard_report_is_dropped)
{
	struct remappr_kbd_state st = {0};

	press(&st, 0x04, true);
	press(&st, 0x04, false);
	expect_settled(0);
}
#endif

/* A media or system key without its interface is dropped, its release too, and
 * the keyboard goes on. */
static void aux_key(void (*send)(uint16_t usage), uint16_t usage, bool have, const char *iface)
{
	const size_t n = have ? 2U : 0U;
	struct remappr_kbd_state st = {0};

	send(usage);
	send(0U);
	if (have) {
		expect(0, iface, (const uint8_t[2]){usage}, 2);
		expect(1, iface, (const uint8_t[2]){0}, 2);
	}
	expect_settled(n);
	press(&st, 0x04, true);
	if (HAVE_KEYBOARD) {
		expect(n, "Remappr Keyboard", (const uint8_t[8]){0, 0, 0x04}, 8);
	}
	expect_settled(n + HAVE_KEYBOARD);
}

ZTEST(hid_interfaces, test_media_key)
{
	aux_key(remappr_host_link_consumer, 0xE9, HAVE_CONSUMER, "Remappr Consumer");
}

ZTEST(hid_interfaces, test_system_key)
{
	aux_key(remappr_host_link_sysctrl, 0x82, HAVE_SYSCTRL, "Remappr System Control");
}

/* A release while the host sleeps asks it to wake, and goes out once it has. */
ZTEST(hid_interfaces, test_release_waits_for_resume)
{
	if (!HAVE_CONSUMER) {
		ztest_test_skip();
	}
	remappr_host_link_consumer(0xE9);
	suspended = true;
	wakeups = 0U;
	remappr_host_link_consumer(0U);
	zassert_equal(wakeups, 1U);
	zassert_equal(sent_count, 1U);
	zassert_true(remappr_host_link_replay_due());
	suspended = false;
	remappr_host_link_consumer(0U);
	expect(1, "Remappr Consumer", (const uint8_t[2]){0}, 2);
	zassert_false(remappr_host_link_replay_due());
}

/* A key let go while no link is ready, and the host only paused: it still shows the
 * key, so the release goes out once it is back. With @p moved another report finds
 * the link gone first. A key pressed meanwhile never reached it. */
static void aux_release_away(void (*send)(uint16_t usage), uint16_t usage, const char *iface,
			     bool moved)
{
	static const struct remappr_kbd_state none;

	send(usage);
	suspended = true;
	reachable = false;
	if (moved) {
		(void)remappr_host_link_submit(&none);
	}
	send(0U);
	send(usage);
	send(0U);
	zassert_equal(sent_count, 1U);
	zassert_false(remappr_host_link_replay_due(), "no link to send it on");
	suspended = false;
	reachable = true;
	zassert_true(remappr_host_link_replay_due(), "the key stays down on the host");
	(void)remappr_host_link_submit(&none);
	expect(1, iface, (const uint8_t[2]){0}, 2);
	zassert_false(remappr_host_link_replay_due());

	/* A whole tap it never saw leaves nothing to send. */
	suspended = true;
	reachable = false;
	send(usage);
	send(0U);
	suspended = false;
	reachable = true;
	zassert_false(remappr_host_link_replay_due());
}

ZTEST(hid_interfaces, test_media_release_while_the_host_is_away)
{
	if (!HAVE_CONSUMER) {
		ztest_test_skip();
	}
	aux_release_away(remappr_host_link_consumer, 0xE9, "Remappr Consumer", false);
}

ZTEST(hid_interfaces, test_media_release_after_the_link_was_left)
{
	if (!HAVE_CONSUMER) {
		ztest_test_skip();
	}
	aux_release_away(remappr_host_link_consumer, 0xE9, "Remappr Consumer", true);
}

ZTEST(hid_interfaces, test_system_release_while_the_host_is_away)
{
	if (!HAVE_SYSCTRL) {
		ztest_test_skip();
	}
	aux_release_away(remappr_host_link_sysctrl, 0x82, "Remappr System Control", false);
}

ZTEST(hid_interfaces, test_system_release_after_the_link_was_left)
{
	if (!HAVE_SYSCTRL) {
		ztest_test_skip();
	}
	aux_release_away(remappr_host_link_sysctrl, 0x82, "Remappr System Control", true);
}

#if defined(CONFIG_REMAPPR_HID_SUBMIT_NONBLOCKING)
/* A host that stops reading never blocks a key; the release waits for it. */
ZTEST(hid_interfaces, test_host_that_stops_reading)
{
	reading = false;
	remappr_host_link_consumer(0xE9);
	remappr_host_link_consumer(0xEA);
	remappr_host_link_consumer(0U); /* both buffers are in flight */
	zassert_equal(sent_count, 2U);
	zassert_true(remappr_host_link_replay_due());
	reading = true;
	host_read(DEVICE_DT_GET(DT_NODELABEL(hid_consumer)));
	host_read(DEVICE_DT_GET(DT_NODELABEL(hid_consumer)));
	remappr_host_link_consumer(0U);
	expect(2, "Remappr Consumer", (const uint8_t[2]){0}, 2);
	zassert_false(remappr_host_link_replay_due());
}
#endif

static void *setup(void)
{
#if defined(CONFIG_REMAPPR_HID)
	zassert_ok(remappr_hid_init());
#else
	zassert_ok(remappr_hid_aux_register());
#endif
	for (size_t i = 0; i < dev_count; i++) {
		dev_ops[i]->iface_ready(devs[i], true);
	}
	remappr_host_link_register_builtins();
	return NULL;
}

/* Every case starts in 6KRO with no key down on the host. */
static void before_each(void *fixture)
{
	static const struct remappr_kbd_state none;

	ARG_UNUSED(fixture);
#if defined(CONFIG_REMAPPR_HID)
	remappr_hid_set_nkro(false);
#endif
	suspended = false;
	reachable = true;
	(void)remappr_host_link_submit(&none);
	sent_count = 0U;
}

ZTEST_SUITE(hid_interfaces, NULL, setup, before_each, NULL, NULL);
