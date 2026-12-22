/*
 * Haptic service tests with no node bus (§7, M10d): remappr_haptic_fire() plays
 * the effect on this device's own `remappr,haptic` actuator, a fake PWM here.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/pwm/pwm_fake.h>
#include <zephyr/fff.h>

#include <remappr/haptic.h>
#include <remappr/haptic_svc.h>

DEFINE_FFF_GLOBALS;

/* 1 ms period on the 1 MHz fake PWM (local.overlay). */
#define PERIOD_CYCLES 1000U

BUILD_ASSERT(!IS_ENABLED(CONFIG_REMAPPR_NODE_BUS), "this configuration has no node bus");

static const struct remappr_haptic_trigger buzz = {
	.effect = REMAPPR_HAPTIC_BUZZ, .intensity = 255, .duration_ms = 50,
};

static void *local_setup(void)
{
	/* Nothing runs the effect yet: refused, not queued on an unset work item. */
	zassert_equal(remappr_haptic_fire(&buzz), -ENODEV, "fire before init");
	zassert_ok(remappr_haptic_init(), "haptic init failed");
	return NULL;
}

ZTEST(haptic_local, test_fire_drives_own_actuator)
{
	zassert_ok(remappr_haptic_fire(&buzz), "fire failed");
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_haptic_current_amplitude(), 255, "buzz not playing");
	zassert_equal(fake_pwm_set_cycles_fake.arg2_val, PERIOD_CYCLES, "PWM period");
	zassert_equal(fake_pwm_set_cycles_fake.arg3_val, PERIOD_CYCLES,
		      "full amplitude did not reach the actuator");

	/* The envelope ends by itself and the actuator goes silent. */
	k_sleep(K_MSEC(60));
	zassert_equal(remappr_haptic_current_amplitude(), 0, "buzz did not end");
	zassert_equal(fake_pwm_set_cycles_fake.arg3_val, 0, "actuator left running");
}

ZTEST(haptic_local, test_fire_rejects_bad_trigger)
{
	const struct remappr_haptic_trigger bad = {.effect = REMAPPR_HAPTIC_EFFECT_COUNT};

	zassert_equal(remappr_haptic_fire(NULL), -EINVAL);
	zassert_equal(remappr_haptic_fire(&bad), -EINVAL);
}

ZTEST_SUITE(haptic_local, NULL, local_setup, NULL, NULL, NULL);
