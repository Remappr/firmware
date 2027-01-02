/*
 * Media and system keys on the buttons of a mouse and a joystick whose board
 * turned the USB keyboard interface off (hid_kbd): from the button through the
 * real node, host-link arbiter and USB interfaces (subsys/remappr/hid/hid.c) to
 * stubbed HID devices. A config that needs the keyboard is refused. With that
 * interface on (CONFIG_TEST_NODE_KEYS) a key works too. A release the host refused
 * is sent again without another input, and the node wakes for nothing else.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/function.h>
#include <remappr/hid_gamepad.h>
#include <remappr/hid_mouse.h>
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#include <remappr/usbd.h>

#include "node_counts.h"
#include "node_run.h"

LOG_MODULE_REGISTER(remappr_usbd, CONFIG_REMAPPR_HID_LOG_LEVEL);

#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#define PERSONALITY REMAPPR_PERSONALITY_MOUSE_NODE
#define NATIVE_FN   REMAPPR_FN_POINTER
static const uint16_t codes[] = {INPUT_BTN_LEFT, INPUT_BTN_RIGHT};
#else
#define PERSONALITY REMAPPR_PERSONALITY_JOYSTICK_NODE
#define NATIVE_FN   REMAPPR_FN_GAMEPAD
static const uint16_t codes[] = {INPUT_BTN_SOUTH, INPUT_BTN_EAST};
#endif

/* ---- the USB stack ----------------------------------------------------------- */

#define DT_DRV_COMPAT zephyr_hid_device
#define HID_DEV(n)                                                                                 \
	DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                              \
			      CONFIG_KERNEL_INIT_PRIORITY_DEVICE, NULL);
DT_INST_FOREACH_STATUS_OKAY(HID_DEV)

static struct {
	const struct device *dev;
	uint16_t usage;
} sent[8];
static size_t sent_count;

/* The host configures an interface as soon as it is registered. */
int hid_device_register(const struct device *dev, const uint8_t *const rdesc, const uint16_t rsize,
			const struct hid_device_ops *const ops)
{
	ARG_UNUSED(rdesc);
	ARG_UNUSED(rsize);
	ops->iface_ready(dev, true);
	return 0;
}

int hid_device_submit_report(const struct device *dev, const uint16_t size,
			     const uint8_t *const report)
{
	zassert_true(sent_count < ARRAY_SIZE(sent));
	sent[sent_count].dev = dev;
	/* One usage, or the keyboard's [modifiers][0][6 keys]. */
	sent[sent_count++].usage = (size == 2U) ? sys_get_le16(report) : report[2];
	return 0;
}

static bool host_asleep; /* it can be woken: the link stays ready and refuses */
static bool host_gone;   /* no link is ready */

bool remappr_usbd_reachable(void)
{
	return !host_gone;
}

bool remappr_hid_mouse_ready(void)
{
	return !host_gone;
}

bool remappr_hid_gamepad_ready(void)
{
	return !host_gone;
}

bool remappr_usbd_suspended(void)
{
	return host_asleep || host_gone;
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

/* ---- the user ------------------------------------------------------------------ */

static struct bb b;
static uint32_t version;

/* Button 0 runs @p type with @p usage, button 1 the system key "sleep". */
static uint8_t push(uint8_t type, uint16_t usage)
{
	const uint16_t idx[NODE_POSITIONS] = {1, 2};

	bb_init(&b);
	bb_personality(&b, PERSONALITY);
	bb_layer(&b, 1, NODE_POSITIONS, 200, 0);
	bb_behaviors_begin(&b, 3);
	bb_behavior(&b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(&b, type, 0, 0, usage, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_SYS_CTRL, 0, 0, 0x82, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, ARRAY_SIZE(idx));
	node_blob_end(&b, ++version);
	return node_push(&b);
}

static void button(unsigned int pos, bool pressed)
{
	(void)input_report_key(NULL, codes[pos], pressed ? 1 : 0, true, K_FOREVER);
	k_msleep(5);
}

static void click(unsigned int pos)
{
	button(pos, true);
	button(pos, false);
}

/* What the host shows on @p dev: the last usage it took, 0 = nothing held. */
static uint16_t shown(const struct device *dev)
{
	for (size_t i = sent_count; i > 0U; i--) {
		if (sent[i - 1U].dev == dev) {
			return sent[i - 1U].usage;
		}
	}
	return 0U;
}

/* How often the node's loop passes in @p ms with no input. */
static uint32_t passes_in(uint32_t ms)
{
	const uint32_t from = node_passes;

	k_msleep(ms);
	return node_passes - from;
}

static void check_buttons(void)
{
	const struct device *const consumer = DEVICE_DT_GET(DT_NODELABEL(hid_consumer));
	const struct device *const sysctrl = DEVICE_DT_GET(DT_NODELABEL(hid_sysctrl));

	sent_count = 0U;
	click(0);
	click(1);
	zassert_equal(sent_count, 4U, "%zu reports", sent_count);
	zassert_equal(sent[0].dev, consumer);
	zassert_equal(sent[0].usage, 0xE9);
	zassert_equal(sent[1].dev, consumer);
	zassert_equal(sent[1].usage, 0U);
	zassert_equal(sent[2].dev, sysctrl);
	zassert_equal(sent[2].usage, 0x82);
	zassert_equal(sent[3].dev, sysctrl);
	zassert_equal(sent[3].usage, 0U);
}

ZTEST(node_media, test_media_and_system_buttons_reach_the_host)
{
	zassert_equal(REMAPPR_FUNCTION_BITS,
		      NATIVE_FN | REMAPPR_FN_CONSUMER | REMAPPR_FN_SYSCTRL |
			      (IS_ENABLED(CONFIG_TEST_NODE_KEYS) ? REMAPPR_FN_KBD : 0U));
	zassert_equal(push(REMAPPR_BH_CONSUMER, 0xE9), REMAPPR_CTRL_OK);
	check_buttons();
#if !defined(CONFIG_TEST_NODE_KEYS)
	/* A key has nowhere to go: refused, and the running config stays. */
	zassert_not_equal(push(REMAPPR_BH_KEY, 0x04), REMAPPR_CTRL_OK);
	check_buttons();
#endif
}

/* The host sleeps when the media and the system key are let go. */
ZTEST(node_media, test_a_refused_release_is_sent_again)
{
	const struct device *const consumer = DEVICE_DT_GET(DT_NODELABEL(hid_consumer));
	const struct device *const sysctrl = DEVICE_DT_GET(DT_NODELABEL(hid_sysctrl));

	zassert_equal(push(REMAPPR_BH_CONSUMER, 0xE9), REMAPPR_CTRL_OK);
	sent_count = 0U;
	button(0, true);
	button(1, true);
	host_asleep = true;
	button(0, false);
	button(1, false);
	k_msleep(200);
	zassert_equal(shown(consumer), 0xE9);
	zassert_equal(shown(sysctrl), 0x82);
	host_asleep = false;
	k_msleep(60);
	zassert_equal(shown(consumer), 0U, "the media key stays down");
	zassert_equal(shown(sysctrl), 0U, "the system key stays down");
	zassert_equal(passes_in(10000), 0U, "nothing is owed any more");
}

#if defined(CONFIG_TEST_NODE_KEYS)
ZTEST(node_media, test_a_refused_key_release_is_sent_again)
{
	const struct device *const kbd = DEVICE_DT_GET(DT_NODELABEL(hid_kbd));

	zassert_equal(push(REMAPPR_BH_KEY, 0x04), REMAPPR_CTRL_OK);
	zassert_equal(passes_in(10000), 0U, "an idle node sleeps");

	sent_count = 0U;
	button(0, true);
	zassert_equal(sent[0].usage, 0x04);
	zassert_equal(passes_in(10000), 0U, "a key held on the host is not owed");
	host_gone = true;
	button(0, false);
	k_msleep(500);
	zassert_equal(shown(kbd), 0x04);
	host_gone = false;
	k_msleep(1000);
	zassert_equal(shown(kbd), 0U, "the key stays down");
	zassert_equal(passes_in(10000), 0U, "nothing is owed any more");
}

/* A host that stays away costs a pass every 50 ms, and none once the node
 * sleeps; the next input brings the release. */
ZTEST(node_media, test_an_absent_host_lets_the_node_sleep)
{
	const struct device *const kbd = DEVICE_DT_GET(DT_NODELABEL(hid_kbd));

	zassert_equal(push(REMAPPR_BH_KEY, 0x04), REMAPPR_CTRL_OK);
	host_gone = true;
	click(0);
	zassert_equal(passes_in(5000), 0U, "a tap the host never saw is not owed");
	host_gone = false;

	sent_count = 0U;
	button(0, true);
	host_gone = true;
	button(0, false);
	k_msleep(2000);
	const uint32_t n = passes_in(5000);

	/* Each sleep may be a 10 ms tick longer. */
	zassert_between_inclusive(n, 80U, 101U, "%u passes", n);
	k_msleep(CONFIG_REMAPPR_POWER_SLEEP_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP);
	zassert_equal(passes_in(10000), 0U, "asleep");
	host_gone = false;
	zassert_equal(passes_in(10000), 0U, "asleep");
	zassert_equal(shown(kbd), 0x04);
	button(1, true);
	zassert_equal(shown(kbd), 0U, "the next input brings it");
	button(1, false);
}
#endif

static void *boot(void)
{
	node_boot_for(GOOD_MS);
	return NULL;
}

static void host_back(void *fixture)
{
	ARG_UNUSED(fixture);
	host_asleep = false;
	host_gone = false;
}

ZTEST_SUITE(node_media, NULL, boot, host_back, NULL, NULL);
