/*
 * The node under test (see node_run.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/app_loop.h>
#include <remappr/control.h>
#include <remappr/device_config.h>
#include <remappr/hid_gamepad.h>
#include <remappr/hid_mouse.h>
#include <remappr/joystick.h>
#include <remappr/safe_mode.h>

#include "node_run.h"

/* ---- the stubbed USB: the function's report and the control interface ---- */

uint32_t node_buttons;
uint32_t node_passes;
uint8_t node_reply[64];
size_t node_reply_len;
static uint8_t request[64];
static size_t request_len;
static bool reset;

int remappr_hid_mouse_register(void)
{
	return 0;
}

__weak int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m)
{
	node_buttons = m->buttons;
	return 0;
}

int remappr_hid_gamepad_register(void)
{
	return 0;
}

__weak int remappr_hid_gamepad_submit(const uint8_t report[REMAPPR_JOY_REPORT_LEN])
{
	node_buttons = sys_get_le32(report); /* the buttons come first */
	return 0;
}

int remappr_usbd_start(void)
{
	return 0;
}

int remappr_control_usb_init(void)
{
	return 0;
}

int remappr_control_usb_poll(uint8_t *req, size_t cap)
{
	const size_t n = request_len;

	/* The loop polls this every pass, on the node's thread. Ended from outside
	 * the thread would leave its waits in the kernel's lists. */
	if (reset) {
		k_thread_abort(k_current_get());
	}
	node_passes++;
	zassert_true(n <= cap);
	memcpy(req, request, n);
	request_len = 0U;
	return (int)n;
}

int remappr_control_usb_send(const uint8_t *resp, size_t len)
{
	memcpy(node_reply, resp, len);
	node_reply_len = len;
	return 0;
}

/* ---- the node ---- */

int node_main(void);

static K_THREAD_STACK_DEFINE(node_stack, 8192);
static struct k_thread node_thread;
static bool running;

static void node_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	(void)node_main();
}

/* Reset the node and let it run for @p run_ms. */
void node_boot_for(uint32_t run_ms)
{
	if (running) {
		reset = true;
		remappr_app_loop_wake();
		zassert_ok(k_thread_join(&node_thread, K_SECONDS(1)));
		reset = false;
	}
	sys_clock_tick_set(0);
	(void)k_thread_create(&node_thread, node_stack, K_THREAD_STACK_SIZEOF(node_stack),
			      node_entry, NULL, NULL, NULL, 0, 0, K_NO_WAIT);
	running = true;
	k_msleep(run_ms);
}

/* Hand the node one control frame, as the host does over USB. */
void node_exchange(const uint8_t *frame, size_t len)
{
	memcpy(request, frame, len);
	node_reply_len = 0U;
	request_len = len;
	remappr_app_loop_wake();
	k_msleep(50);
	zassert_true(node_reply_len >= REMAPPR_CONTROL_RESP_HDR_LEN, "the node does not answer");
}

/* One flat control request. @return its status. */
uint8_t node_control(uint8_t cmd, const uint8_t *arg, uint8_t len)
{
	uint8_t frame[64] = {cmd, 0x42, len, 0U};

	if (len != 0U) {
		memcpy(&frame[4], arg, len);
	}
	node_exchange(frame, 4U + len);
	return node_reply[2];
}

void node_blob_end(struct bb *b, uint32_t version)
{
	bb_finalize(b, 1, 1, version);
	while ((b->len % 16U) != 0U) {
		bb_put8(b, 0);
	}
}

uint8_t node_push(const struct bb *b)
{
	zassert_equal(node_control(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0U), REMAPPR_CTRL_OK);
	for (size_t off = 0U; off < b->len; off += 48U) {
		zassert_equal(node_control(REMAPPR_CMD_WRITE_CONFIG_CHUNK, &b->buf[off],
					   (uint8_t)MIN(48U, b->len - off)), REMAPPR_CTRL_OK);
	}
	return node_control(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0U);
}

static int apply_nothing(const uint8_t *blob, size_t len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return 0;
}

void node_store(const struct bb *b, uint8_t personality)
{
	static struct remappr_device_config_desc writer = {.apply = apply_nothing};

	writer.personality = personality;
	zassert_ok(remappr_device_config_init(&writer));
	zassert_ok(remappr_device_config_adopt(b->buf, b->len));
}

void node_power_lost(void)
{
	const struct remappr_safe_persist_backend *be = remappr_safe_mode_retained_backend();
	const struct remappr_safe_mode_state lost = {0};

	zassert_ok(be->store(be->ctx, &lost, sizeof(lost)));
}
