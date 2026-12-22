/*
 * Safe mode on a mouse node (§G): the node runtime (app/remappr/src/node) with
 * the mouse function, booted again and again over one retained boot counter and
 * one config store. A reset ends the node's thread and puts the uptime back to
 * 0; retained RAM and flash stay, as they do over a warm reset.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/input/input.h>
#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include <remappr/app_loop.h>
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/device_config.h>
#include <remappr/diagnostics.h>
#include <remappr/hid_mouse.h>
#include <remappr/safe_mode.h>

#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */
#include "node_safe_mode.h"

/* A reset well before the boot is marked good, and one well after. */
#define EARLY_MS (CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS / 4)
#define GOOD_MS  (CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS + 1000)

/* ---- the stubbed USB: the pointer report and the control interface ---- */

static uint8_t buttons;
static uint8_t request[64];
static size_t request_len;
static uint8_t reply[64];
static size_t reply_len;
static bool reset;

int remappr_hid_mouse_register(void)
{
	return 0;
}

int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m)
{
	buttons = m->buttons;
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
	zassert_true(n <= cap);
	memcpy(req, request, n);
	request_len = 0U;
	return (int)n;
}

int remappr_control_usb_send(const uint8_t *resp, size_t len)
{
	memcpy(reply, resp, len);
	reply_len = len;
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
static void boot_for(uint32_t run_ms)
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

static uint16_t boot_attempts(void)
{
	struct remappr_safe_mode_state st;

	(void)remappr_safe_mode_load(remappr_safe_mode_retained_backend(), &st);
	return st.boot_attempts;
}

/* Hand the node one control frame, as the host does over USB. */
static void exchange(const uint8_t *frame, size_t len)
{
	memcpy(request, frame, len);
	reply_len = 0U;
	request_len = len;
	remappr_app_loop_wake();
	k_msleep(50);
	zassert_true(reply_len >= REMAPPR_CONTROL_RESP_HDR_LEN, "the node does not answer");
}

/* One flat control request. @return its status. */
static uint8_t control(uint8_t cmd, const uint8_t *arg, uint8_t len)
{
	uint8_t frame[64] = {cmd, 0x42, len, 0U};

	if (len != 0U) {
		memcpy(&frame[4], arg, len);
	}
	exchange(frame, 4U + len);
	return reply[2];
}

/* What the node reports about itself, asked over control. */
static struct remappr_diagnostics diagnostics(void)
{
	struct remappr_diagnostics d;

	zassert_equal(control(REMAPPR_CMD_GET_DIAGNOSTICS, NULL, 0U), REMAPPR_CTRL_OK);
	zassert_equal(remappr_diagnostics_decode(&reply[REMAPPR_CONTROL_RESP_HDR_LEN],
						 reply_len - REMAPPR_CONTROL_RESP_HDR_LEN, &d),
		      REMAPPR_DIAG_OK);
	return d;
}

static struct bb b;

/* A config that swaps the left and right buttons. */
static void build_swapped(uint32_t version)
{
	static const uint8_t map[8] = {1, 0, 2, 3, 4, 5, 6, 7};

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(&b, REMAPPR_PERSONALITY_MOUSE_NODE);
	bb_table_end(&b);
	bb_mouse_v2(&b, 0U, 0U, NULL, 0U, 1U, map);
	bb_finalize(&b, 1, 1, version);
	while ((b.len % 16U) != 0U) {
		bb_put8(&b, 0); /* the blob alignment, as the host pads */
	}
}

/* Push that config to the running mouse. */
static void push_swapped(uint32_t version)
{
	build_swapped(version);
	zassert_equal(control(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0U), REMAPPR_CTRL_OK);
	for (size_t off = 0U; off < b.len; off += 48U) {
		zassert_equal(control(REMAPPR_CMD_WRITE_CONFIG_CHUNK, &b.buf[off],
				      (uint8_t)MIN(48U, b.len - off)), REMAPPR_CTRL_OK);
	}
	zassert_equal(control(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0U), REMAPPR_CTRL_OK);
}

/* What the left button reports: 0x02 under the pushed config, else 0x01. */
static uint8_t left_click(void)
{
	(void)input_report_key(NULL, INPUT_BTN_LEFT, 1, true, K_FOREVER);
	k_msleep(20);

	const uint8_t pressed = buttons;

	(void)input_report_key(NULL, INPUT_BTN_LEFT, 0, true, K_FOREVER);
	k_msleep(20);
	zassert_equal(buttons, 0U, "released");
	return pressed;
}

#define BY_CONFIG  0x02U
#define BY_DEFAULT 0x01U

static uint32_t version;

static int apply_nothing(const uint8_t *blob, size_t len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return 0;
}

/* The first config, in flash before the mouse first boots: the config service
 * scans the slots once per image, which a reset here cannot repeat. */
static void *store_a_config(void)
{
	static const struct remappr_device_config_desc writer = {
		.personality = REMAPPR_PERSONALITY_MOUSE_NODE,
		.apply = apply_nothing,
	};

	build_swapped(++version);
	zassert_ok(remappr_device_config_init(&writer));
	zassert_ok(remappr_device_config_adopt(b.buf, b.len));
	return NULL;
}

/* A power cycle (retained RAM lost), then a good boot on the stored config. */
static void before(void *fixture)
{
	const struct remappr_safe_persist_backend *be = remappr_safe_mode_retained_backend();
	const struct remappr_safe_mode_state lost = {0};

	ARG_UNUSED(fixture);
	zassert_ok(be->store(be->ctx, &lost, sizeof(lost)));
	boot_for(GOOD_MS);
	zassert_equal(boot_attempts(), 0U, "a good boot");
	zassert_equal(left_click(), BY_CONFIG);
}

ZTEST(node_safe_mode, test_good_boots_never_trip)
{
	for (int i = 0; i < 4 * CONFIG_REMAPPR_SAFE_MODE_THRESHOLD; i++) {
		boot_for(GOOD_MS);
		zassert_false(node_recovery(), "boot %d", i);
		zassert_equal(boot_attempts(), 0U, "boot %d marked good", i);
	}
	zassert_equal(left_click(), BY_CONFIG);
	zassert_false(diagnostics().safe_mode);
	zassert_equal(diagnostics().personality, REMAPPR_PERSONALITY_MOUSE_NODE);
}

/* The idle loop sleeps until an event: it must still wake to mark the boot. */
ZTEST(node_safe_mode, test_an_early_reset_then_a_good_boot_starts_over)
{
	for (int i = 0; i < 4; i++) {
		boot_for(EARLY_MS);
		zassert_equal(boot_attempts(), 1U, "not marked good yet");
		boot_for(GOOD_MS);
		zassert_false(node_recovery());
		zassert_equal(boot_attempts(), 0U);
	}
}

ZTEST(node_safe_mode, test_early_resets_trip_recovery)
{
	for (int i = 1; i < CONFIG_REMAPPR_SAFE_MODE_THRESHOLD; i++) {
		boot_for(EARLY_MS);
		zassert_false(node_recovery(), "early reset %d", i);
		zassert_equal(left_click(), BY_CONFIG);
	}
	boot_for(EARLY_MS);
	zassert_true(node_recovery(), "tripped");
	zassert_equal(left_click(), BY_DEFAULT, "the stored config does not run");
	zassert_true(diagnostics().safe_mode, "control answers, and says so");
	zassert_equal(diagnostics().personality, REMAPPR_PERSONALITY_RECOVERY);
	zassert_equal(diagnostics().boot_attempts, CONFIG_REMAPPR_SAFE_MODE_THRESHOLD);

	/* Sticky: a long recovery boot does not clear its own trip. */
	boot_for(GOOD_MS);
	zassert_true(node_recovery());
	boot_for(EARLY_MS);
	zassert_true(node_recovery());

	/* A host re-flash is the way out: it runs at once, and after a reset. */
	push_swapped(++version);
	zassert_equal(left_click(), BY_CONFIG);
	boot_for(EARLY_MS);
	zassert_false(node_recovery());
	zassert_equal(left_click(), BY_CONFIG);
	zassert_false(diagnostics().safe_mode);
	zassert_equal(diagnostics().personality, REMAPPR_PERSONALITY_MOUSE_NODE);
}

/* The live tweaks (settings remappr/mouse/live) do not run in recovery, but they
 * must still be there for the config they belong to. */
static int count_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		    void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(cb_arg);
	*(int *)param += (len != 0U) ? 1 : 0;
	return 0;
}

ZTEST(node_safe_mode, test_recovery_keeps_the_live_settings)
{
	static const uint8_t invert_wheel[] = {
		REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION, REMAPPR_NS_MOUSE,
		0, 0x17, 0, 0, 0, 0, /* flags, request id, target, reserved */
		REMAPPR_MOUSE_SET_SCROLL_MODE, 0x42, 1, 0, REMAPPR_MOUSE_SCROLL_INVERTED,
	};
	int stored = 0;

	exchange(invert_wheel, sizeof(invert_wheel));
	k_msleep(CONFIG_REMAPPR_MOUSE_LIVE_SAVE_DELAY_MS + 100);
	zassert_ok(settings_load_subtree_direct("remappr/mouse/live", count_cb, &stored));
	zassert_equal(stored, 1, "saved");

	stored = 0;
	zassert_ok(remappr_safe_mode_force_recovery(remappr_safe_mode_retained_backend()));
	boot_for(GOOD_MS);
	zassert_true(node_recovery());
	zassert_ok(settings_load_subtree_direct("remappr/mouse/live", count_cb, &stored));
	zassert_equal(stored, 1, "still saved");
}

ZTEST_SUITE(node_safe_mode, NULL, store_a_config, before, NULL, NULL);
