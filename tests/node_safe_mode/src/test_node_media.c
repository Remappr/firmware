/*
 * Media and system keys on the buttons of a mouse and a joystick whose board
 * turned the USB keyboard interface off (hid_kbd): from the button through the
 * real node, host-link arbiter and USB interfaces (subsys/remappr/hid/hid.c) to
 * stubbed HID devices. A config that needs the keyboard is refused.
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
	zassert_equal(size, 2U);
	sent[sent_count].dev = dev;
	sent[sent_count++].usage = sys_get_le16(report);
	return 0;
}

bool remappr_hid_mouse_ready(void)
{
	return true;
}

bool remappr_hid_gamepad_ready(void)
{
	return true;
}

bool remappr_usbd_suspended(void)
{
	return false;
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

static void click(unsigned int pos)
{
	(void)input_report_key(NULL, codes[pos], 1, true, K_FOREVER);
	k_msleep(20);
	(void)input_report_key(NULL, codes[pos], 0, true, K_FOREVER);
	k_msleep(20);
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
	zassert_equal(REMAPPR_FUNCTION_BITS, NATIVE_FN | REMAPPR_FN_CONSUMER | REMAPPR_FN_SYSCTRL);
	node_boot_for(GOOD_MS);
	zassert_equal(push(REMAPPR_BH_CONSUMER, 0xE9), REMAPPR_CTRL_OK);
	check_buttons();
	/* A key has nowhere to go: refused, and the running config stays. */
	zassert_not_equal(push(REMAPPR_BH_KEY, 0x04), REMAPPR_CTRL_OK);
	check_buttons();
}

ZTEST_SUITE(node_media, NULL, NULL, NULL, NULL, NULL);
