/*
 * The power service (subsys/remappr/power/power_svc.c) on native_sim: the idle
 * clock deepens ACTIVE -> IDLE -> SLEEP on the system work queue, any input
 * wakes it, listeners hear every change, external power holds it ACTIVE, a
 * config's TBL_POWER overrides the build timeouts (and an unreadable one falls
 * back to them), and power off is refused where nothing could wake the device.
 *
 * Build defaults (prj.conf): idle 100 ms, sleep 300 ms, never off. Time is
 * simulated, so second-long config timeouts cost nothing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/power.h>
#include <remappr/power_svc.h>

#include "blob_builder.h"

#define BATTERY IS_ENABLED(CONFIG_REMAPPR_POWER_BATTERY_ONLY)

/* ---- listener ------------------------------------------------------------- */

#define HEARD_MAX 16
static enum remappr_power_level heard[HEARD_MAX];
static size_t heard_n;

static void on_change(enum remappr_power_level level)
{
	if (heard_n < HEARD_MAX) {
		heard[heard_n++] = level;
	}
}

REMAPPR_POWER_LISTENER_DEFINE(test_listener, on_change);

/* ---- helpers -------------------------------------------------------------- */

/* Let the service's work item run. */
static void settle(void)
{
	k_sleep(K_MSEC(1));
}

/* Back to ACTIVE on the build defaults, with nothing heard yet. */
static void fresh(void *f)
{
	ARG_UNUSED(f);
	remappr_power_svc_apply(NULL);
	remappr_power_svc_activity();
	settle();
	heard_n = 0;
}

static enum remappr_power_level level_after(uint32_t ms)
{
	k_sleep(K_MSEC(ms));
	return remappr_power_svc_level();
}

static struct bb blob;

/* A blob whose TBL_POWER (version @p ver) is @p body. */
static void power_blob(uint16_t ver, const uint8_t *body, size_t len)
{
	bb_init(&blob);
	bb_table_begin(&blob, REMAPPR_TBL_POWER, ver);
	for (size_t i = 0; i < len; i++) {
		bb_put8(&blob, body[i]);
	}
	bb_table_end(&blob);
	bb_finalize(&blob, 1, 1, 1);
}

/* The 16-byte TBL_POWER v1 body. */
static void power_body(uint8_t out[REMAPPR_POWER_SETTINGS_LEN], uint16_t set, uint32_t idle,
		       uint32_t sleep, uint32_t off)
{
	memset(out, 0, REMAPPR_POWER_SETTINGS_LEN);
	out[0] = (uint8_t)set;
	out[1] = (uint8_t)(set >> 8);
	sys_put_le32(idle, &out[4]);
	sys_put_le32(sleep, &out[8]);
	sys_put_le32(off, &out[12]);
}

static void *setup(void)
{
	zassert_ok(remappr_power_svc_start());
	zassert_ok(remappr_power_svc_start(), "idempotent");
	return NULL;
}

/* ---- both images ---------------------------------------------------------- */

ZTEST(power_svc, test_starts_active)
{
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE);
}

ZTEST(power_svc, test_off_refused_without_wake_source)
{
	/* native_sim has no wake backend: OFF is never entered. */
	zassert_false(remappr_power_off_capable());
	zassert_equal(remappr_power_svc_off_now(), -ENOTSUP);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE);
}

ZTEST(power_svc, test_config_check)
{
	uint8_t body[REMAPPR_POWER_SETTINGS_LEN];

	zassert_equal(remappr_power_svc_config_check(NULL, 0), 0, "no blob");

	bb_init(&blob);
	bb_layer(&blob, 1, 1, 200, 0);
	bb_finalize(&blob, 1, 1, 1);
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len), REMAPPR_CONFIG_OK,
		      "absent table");

	power_body(body, REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP, 2000, 60000, 0);
	power_blob(1, body, sizeof(body));
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len), REMAPPR_CONFIG_OK);

	power_body(body, REMAPPR_POWER_SET_IDLE, REMAPPR_POWER_IDLE_MS_MIN - 1U, 0, 0);
	power_blob(1, body, sizeof(body));
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len),
		      REMAPPR_CONFIG_ERR_BOUNDS, "idle below 1 s");

	power_body(body, REMAPPR_POWER_SET_OFF, 0, 0, REMAPPR_POWER_OFF_MS_MAX + 1U);
	power_blob(1, body, sizeof(body));
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len),
		      REMAPPR_CONFIG_ERR_BOUNDS, "off past 7 days");

	/* A clear set bit ignores its field, however wild. */
	power_body(body, 0, 1, 1, 1);
	power_blob(1, body, sizeof(body));
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len), REMAPPR_CONFIG_OK);

	power_blob(2, body, sizeof(body));
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len),
		      REMAPPR_CONFIG_ERR_TABLE_VER);

	power_blob(1, body, sizeof(body) - 1U);
	zassert_equal(remappr_power_svc_config_check(blob.buf, blob.len),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME, "short table");
}

/* TBL_POWER is host-written: random bodies of every length never crash the
 * check and always answer a remappr_config_result. */
ZTEST(power_svc, test_config_check_fuzz)
{
	uint8_t body[40];
	uint32_t rng = 0xC0FFEEU;

	for (int iter = 0; iter < 5000; iter++) {
		rng = rng * 1664525U + 1013904223U;
		const size_t len = (rng >> 8) % (sizeof(body) + 1U);

		for (size_t i = 0; i < len; i++) {
			rng = rng * 1664525U + 1013904223U;
			body[i] = (uint8_t)(rng >> 16);
		}
		power_blob((uint16_t)(1U + ((rng >> 4) & 1U)), body, len);

		const int rc = remappr_power_svc_config_check(blob.buf, blob.len);

		zassert_true(rc <= 0 && rc >= REMAPPR_CONFIG_ERR_DEVICE, "rc=%d", rc);
	}
}

/* ---- battery image: the clock runs --------------------------------------- */

ZTEST(power_svc, test_levels_deepen)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_POWER_BATTERY_ONLY);

	zassert_equal(level_after(50), REMAPPR_POWER_ACTIVE, "before idle");
	zassert_equal(level_after(100), REMAPPR_POWER_IDLE, "after 150 ms");
	zassert_equal(level_after(200), REMAPPR_POWER_SLEEP, "after 350 ms");
	zassert_equal(level_after(5000), REMAPPR_POWER_SLEEP, "never off");

	zassert_equal(heard_n, 2, "two changes, heard %zu", heard_n);
	zassert_equal(heard[0], REMAPPR_POWER_IDLE);
	zassert_equal(heard[1], REMAPPR_POWER_SLEEP);
}

ZTEST(power_svc, test_activity_wakes)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_POWER_BATTERY_ONLY);

	zassert_equal(level_after(400), REMAPPR_POWER_SLEEP);
	remappr_power_svc_activity();
	settle();
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE);
	zassert_equal(heard[heard_n - 1U], REMAPPR_POWER_ACTIVE, "listeners hear the wake");

	/* The clock restarts from the activity. */
	zassert_equal(level_after(50), REMAPPR_POWER_ACTIVE);
	zassert_equal(level_after(100), REMAPPR_POWER_IDLE);
}

ZTEST(power_svc, test_input_event_is_activity)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_POWER_BATTERY_ONLY);

	zassert_equal(level_after(150), REMAPPR_POWER_IDLE);
	zassert_ok(input_report_key(NULL, INPUT_KEY_A, 1, true, K_FOREVER));
	settle();
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "any input wakes");
	/* Let it go: a key still down keeps the device awake (#63), which would
	 * hold every later test at ACTIVE. */
	zassert_ok(input_report_key(NULL, INPUT_KEY_A, 0, true, K_FOREVER));
	settle();
}

ZTEST(power_svc, test_settings_override_defaults)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_POWER_BATTERY_ONLY);

	/* Idle and sleep set to never: the clock stays ACTIVE. */
	const struct remappr_power_settings never = {
		.set = REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP,
	};

	remappr_power_svc_apply(&never);
	zassert_equal(level_after(2000), REMAPPR_POWER_ACTIVE);

	/* Only sleep set: idle keeps the build default (100 ms). */
	const struct remappr_power_settings late_sleep = {
		.set = REMAPPR_POWER_SET_SLEEP,
		.t = {.sleep_ms = 1000},
	};

	remappr_power_svc_apply(&late_sleep);
	remappr_power_svc_activity();
	settle();
	zassert_equal(level_after(150), REMAPPR_POWER_IDLE, "idle default kept");
	zassert_equal(level_after(500), REMAPPR_POWER_IDLE, "sleep moved out");
	zassert_equal(level_after(400), REMAPPR_POWER_SLEEP, "sleep at 1 s");
}

ZTEST(power_svc, test_config_apply)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_POWER_BATTERY_ONLY);

	uint8_t body[REMAPPR_POWER_SETTINGS_LEN];

	/* A valid table: idle at 1 s, never sleep. */
	power_body(body, REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP, 1000, 0, 0);
	power_blob(1, body, sizeof(body));
	remappr_power_svc_config_apply(blob.buf, blob.len);
	remappr_power_svc_activity();
	settle();
	zassert_equal(level_after(500), REMAPPR_POWER_ACTIVE, "idle moved to 1 s");
	zassert_equal(level_after(600), REMAPPR_POWER_IDLE);
	zassert_equal(level_after(5000), REMAPPR_POWER_IDLE, "never sleeps");

	/* An unreadable table: the build defaults again. */
	power_body(body, REMAPPR_POWER_SET_IDLE, 1, 0, 0);
	power_blob(1, body, sizeof(body));
	remappr_power_svc_config_apply(blob.buf, blob.len);
	remappr_power_svc_activity();
	settle();
	zassert_equal(level_after(400), REMAPPR_POWER_SLEEP, "defaults: sleep at 300 ms");

	/* No blob: the defaults too. */
	remappr_power_svc_config_apply(NULL, 0);
	remappr_power_svc_activity();
	settle();
	zassert_equal(level_after(150), REMAPPR_POWER_IDLE);
}

ZTEST(power_svc, test_external_ignored_on_battery_only)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_POWER_BATTERY_ONLY);

	remappr_power_svc_set_external(true);
	zassert_equal(level_after(400), REMAPPR_POWER_SLEEP, "bench battery still sleeps");
}

/* ---- default image: no battery source = external power -------------------- */

ZTEST(power_svc, test_external_never_sleeps)
{
	if (BATTERY) {
		ztest_test_skip();
	}

	zassert_equal(level_after(5000), REMAPPR_POWER_ACTIVE);
	zassert_equal(heard_n, 0, "no change heard");
}

ZTEST(power_svc, test_external_power_goes_and_comes)
{
	if (BATTERY) {
		ztest_test_skip();
	}

	remappr_power_svc_set_external(false);
	zassert_equal(level_after(150), REMAPPR_POWER_IDLE, "on battery the clock runs");
	zassert_equal(level_after(200), REMAPPR_POWER_SLEEP);

	remappr_power_svc_set_external(true);
	settle();
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "power back: awake");
	zassert_equal(level_after(5000), REMAPPR_POWER_ACTIVE, "and stays");
}

ZTEST_SUITE(power_svc, NULL, setup, fresh, NULL, NULL);
