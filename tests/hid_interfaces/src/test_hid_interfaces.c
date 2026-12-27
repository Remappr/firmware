/*
 * USB HID interfaces a board turns off in devicetree (status = "disabled"):
 * what still reaches the host, through the real host-link arbiter and the real
 * keyboard interface (subsys/remappr/hid/hid.c) over stubbed HID devices. The
 * same cases run with every interface on and with NKRO, or media and system
 * control, or all three off (testcase.yaml).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/ztest.h>

#include <remappr/function.h>
#include <remappr/hid.h>
#include <remappr/host_link.h>
#include <remappr/usbd.h>

LOG_MODULE_REGISTER(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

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

int hid_device_submit_report(const struct device *dev, const uint16_t size,
			     const uint8_t *const report)
{
	zassert_true(sent_count < ARRAY_SIZE(sent));
	sent[sent_count].iface = dev->name;
	sent[sent_count].len = size;
	memcpy(sent[sent_count++].data, report, size);
	return 0;
}

int remappr_usbd_start(void)
{
	return 0;
}

bool remappr_usbd_suspended(void)
{
	return false;
}

bool remappr_usbd_reachable(void)
{
	return true;
}

int remappr_usbd_wakeup(void)
{
	return 0;
}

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
	zassert_equal(dev_count, 1U + HAVE_NKRO + HAVE_CONSUMER + HAVE_SYSCTRL);
	zassert_true(remappr_hid_ready());
	zassert_equal(REMAPPR_FUNCTION_BITS, REMAPPR_FN_KBD |
						     (HAVE_CONSUMER ? REMAPPR_FN_CONSUMER : 0U) |
						     (HAVE_SYSCTRL ? REMAPPR_FN_SYSCTRL : 0U));
}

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
	expect(n, "Remappr Keyboard", (const uint8_t[8]){0, 0, 0x04}, 8);
	expect_settled(n + 1U);
}

ZTEST(hid_interfaces, test_media_key)
{
	aux_key(remappr_host_link_consumer, 0xE9, HAVE_CONSUMER, "Remappr Consumer");
}

ZTEST(hid_interfaces, test_system_key)
{
	aux_key(remappr_host_link_sysctrl, 0x82, HAVE_SYSCTRL, "Remappr System Control");
}

static void *setup(void)
{
	zassert_ok(remappr_hid_init());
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
	remappr_hid_set_nkro(false);
	(void)remappr_host_link_submit(&none);
	sent_count = 0U;
}

ZTEST_SUITE(hid_interfaces, NULL, setup, before_each, NULL, NULL);
