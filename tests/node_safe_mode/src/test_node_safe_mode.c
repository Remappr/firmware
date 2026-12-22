/*
 * Safe mode on a mouse node (§G): the node runtime (app/remappr/src/node) with
 * the mouse function, booted again and again (node_run.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/input/input.h>
#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/diagnostics.h>
#include <remappr/safe_mode.h>

#include "node_run.h"
#include "node_safe_mode.h"

static uint16_t boot_attempts(void)
{
	struct remappr_safe_mode_state st;

	(void)remappr_safe_mode_load(remappr_safe_mode_retained_backend(), &st);
	return st.boot_attempts;
}

/* What the node reports about itself, asked over control. */
static struct remappr_diagnostics diagnostics(void)
{
	struct remappr_diagnostics d;

	zassert_equal(node_control(REMAPPR_CMD_GET_DIAGNOSTICS, NULL, 0U), REMAPPR_CTRL_OK);
	zassert_equal(remappr_diagnostics_decode(&node_reply[REMAPPR_CONTROL_RESP_HDR_LEN],
						 node_reply_len - REMAPPR_CONTROL_RESP_HDR_LEN, &d),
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
	node_blob_end(&b, version);
}

/* Push that config to the running mouse. */
static void push_swapped(uint32_t version)
{
	build_swapped(version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
}

/* What the left button reports: 0x02 under the pushed config, else 0x01. */
static uint8_t left_click(void)
{
	(void)input_report_key(NULL, INPUT_BTN_LEFT, 1, true, K_FOREVER);
	k_msleep(20);

	const uint8_t pressed = (uint8_t)node_buttons;

	(void)input_report_key(NULL, INPUT_BTN_LEFT, 0, true, K_FOREVER);
	k_msleep(20);
	zassert_equal(node_buttons, 0U, "released");
	return pressed;
}

#define BY_CONFIG  0x02U
#define BY_DEFAULT 0x01U

static uint32_t version;

static void *store_a_config(void)
{
	build_swapped(++version);
	node_store(&b, REMAPPR_PERSONALITY_MOUSE_NODE);
	return NULL;
}

/* A power cycle (retained RAM lost), then a good boot on the stored config. */
static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	node_power_lost();
	node_boot_for(GOOD_MS);
	zassert_equal(boot_attempts(), 0U, "a good boot");
	zassert_equal(left_click(), BY_CONFIG);
}

ZTEST(node_safe_mode, test_good_boots_never_trip)
{
	for (int i = 0; i < 4 * CONFIG_REMAPPR_SAFE_MODE_THRESHOLD; i++) {
		node_boot_for(GOOD_MS);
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
		node_boot_for(EARLY_MS);
		zassert_equal(boot_attempts(), 1U, "not marked good yet");
		node_boot_for(GOOD_MS);
		zassert_false(node_recovery());
		zassert_equal(boot_attempts(), 0U);
	}
}

ZTEST(node_safe_mode, test_early_resets_trip_recovery)
{
	for (int i = 1; i < CONFIG_REMAPPR_SAFE_MODE_THRESHOLD; i++) {
		node_boot_for(EARLY_MS);
		zassert_false(node_recovery(), "early reset %d", i);
		zassert_equal(left_click(), BY_CONFIG);
	}
	node_boot_for(EARLY_MS);
	zassert_true(node_recovery(), "tripped");
	zassert_equal(left_click(), BY_DEFAULT, "the stored config does not run");
	zassert_true(diagnostics().safe_mode, "control answers, and says so");
	zassert_equal(diagnostics().personality, REMAPPR_PERSONALITY_RECOVERY);
	zassert_equal(diagnostics().boot_attempts, CONFIG_REMAPPR_SAFE_MODE_THRESHOLD);

	/* Sticky: a long recovery boot does not clear its own trip. */
	node_boot_for(GOOD_MS);
	zassert_true(node_recovery());
	node_boot_for(EARLY_MS);
	zassert_true(node_recovery());

	/* A host re-flash is the way out: it runs at once, and after a reset. */
	push_swapped(++version);
	zassert_equal(left_click(), BY_CONFIG);
	node_boot_for(EARLY_MS);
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

	node_exchange(invert_wheel, sizeof(invert_wheel));
	k_msleep(CONFIG_REMAPPR_MOUSE_LIVE_SAVE_DELAY_MS + 100);
	zassert_ok(settings_load_subtree_direct("remappr/mouse/live", count_cb, &stored));
	zassert_equal(stored, 1, "saved");

	stored = 0;
	zassert_ok(remappr_safe_mode_force_recovery(remappr_safe_mode_retained_backend()));
	node_boot_for(GOOD_MS);
	zassert_true(node_recovery());
	zassert_ok(settings_load_subtree_direct("remappr/mouse/live", count_cb, &stored));
	zassert_equal(stored, 1, "still saved");
}

ZTEST_SUITE(node_safe_mode, NULL, store_a_config, before, NULL, NULL);
