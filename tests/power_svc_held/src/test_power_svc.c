/*
 * Power service on its real timer, native_sim: input events drive the idle
 * clock (idle 20 ms, sleep 60 ms here, prj.conf), and the level it applies is
 * what remappr_power_svc_level() reports.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/power_svc.h>

/* Well past the sleep timeout, so a level that can be reached has been. */
#define PAST_SLEEP_MS (CONFIG_REMAPPR_POWER_SLEEP_MS * 3)

static void *setup(void)
{
	zassert_equal(remappr_power_svc_start(), 0);
	return NULL;
}

static void key(uint16_t code, int value)
{
	zassert_equal(input_report_key(NULL, code, value, true, K_FOREVER), 0);
}

/* Movement with no key involved: activity, then the clock runs down. */
static void move(void)
{
	zassert_equal(input_report_rel(NULL, INPUT_REL_X, 1, true, K_FOREVER), 0);
}

ZTEST(power_svc_held, test_untouched_device_sleeps)
{
	move();
	k_msleep(1);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "activity wakes");

	k_msleep(PAST_SLEEP_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP,
		      "no input for the sleep timeout: sleep");
}

/* Audit 2026-11 #63: a key press is one event; holding the key sends nothing
 * more. The device must not sleep while it is held (a slow sleep scan and a
 * sleeping radio would delay its release, and other keys, on the host). */
ZTEST(power_svc_held, test_no_sleep_while_a_key_is_held)
{
	key(INPUT_KEY_A, 1);
	k_msleep(PAST_SLEEP_MS);
	zassert_true(remappr_power_svc_level() < REMAPPR_POWER_SLEEP,
		     "a held key keeps the device out of sleep (level %d)",
		     remappr_power_svc_level());

	key(INPUT_KEY_A, 0);
	k_msleep(PAST_SLEEP_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP,
		      "released: the clock runs from the release and sleeps");
}

/* Two keys down, one released: the other still holds the device awake. */
ZTEST(power_svc_held, test_no_sleep_until_every_key_is_released)
{
	key(INPUT_KEY_A, 1);
	key(INPUT_KEY_B, 1);
	key(INPUT_KEY_A, 0);
	k_msleep(PAST_SLEEP_MS);
	zassert_true(remappr_power_svc_level() < REMAPPR_POWER_SLEEP,
		     "B still held (level %d)", remappr_power_svc_level());

	key(INPUT_KEY_B, 0);
	k_msleep(PAST_SLEEP_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP);
}

ZTEST_SUITE(power_svc_held, NULL, setup, NULL, NULL, NULL);
