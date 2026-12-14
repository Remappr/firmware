/*
 * A battery stick idles (audit 2026-11 #2): the power service ignores the
 * axes' own events, ADC noise inside the activity band is not activity, a real
 * move is, and asleep the axes stop sampling. A stick held off centre keeps the
 * device from sleeping (it would stop sampling under the deflection).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the axes power behaviour, no abstraction

#include <zephyr/device.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/input/input.h>
#include <zephyr/pm/device.h>
#include <zephyr/ztest.h>

#include <remappr/part_axes.h>
#include <remappr/part_registry.h>
#include <remappr/power_svc.h>

#define IDLE_MS  100
#define SLEEP_MS (5 * IDLE_MS)
#define CENTRE   2047 /* the uncalibrated centre of the 0..4095 range */

static const struct device *const stick = DEVICE_DT_GET(DT_NODELABEL(stick));

static void *power_setup(void)
{
	const struct remappr_power_settings s = {
		.set = REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP | REMAPPR_POWER_SET_OFF,
		.t = {.idle_ms = IDLE_MS, .sleep_ms = SLEEP_MS, .off_ms = 0U},
	};

	remappr_power_svc_apply(&s);
	zassert_ok(remappr_power_svc_start());
	return NULL;
}

ZTEST_SUITE(axes_power, NULL, power_setup, NULL, NULL, NULL);

/* Feed noise around @p at on both inputs for @p ms (by the clock: a sleep
 * may run longer than asked). */
static void noise(int32_t at, uint32_t ms)
{
	const int64_t end = k_uptime_get() + ms;

	for (uint32_t n = 0; k_uptime_get() < end; n++) {
		const int32_t d = (int32_t)(n % 3U) * 8 - 8; /* -8, 0, +8 */

		(void)remappr_axes_feed(stick, INPUT_ABS_X, at + d);
		(void)remappr_axes_feed(stick, INPUT_ABS_Y, at - d);
		k_msleep(10);
	}
}

ZTEST(axes_power, test_noise_lets_it_idle_a_move_wakes_it)
{
	noise(2000, 3 * IDLE_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_IDLE,
		      "ADC noise is not activity");

	(void)remappr_axes_feed(stick, INPUT_ABS_X, 2600); /* a real push */
	k_msleep(5);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE,
		      "a move past the band is activity");
}

ZTEST(axes_power, test_own_events_are_not_activity)
{
	noise(2600, 3 * IDLE_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_IDLE, NULL);

	/* The axes' events reach the power service too; they are the adapter's
	 * to judge, so even a large one does not wake it by itself. */
	zassert_ok(input_report_abs(stick, INPUT_ABS_X, 100, true, K_FOREVER));
	k_msleep(5);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_IDLE,
		      "an axes event alone is not activity");
}

ZTEST(axes_power, test_held_off_centre_never_sleeps)
{
	enum pm_device_state st;

	noise(CENTRE, 2 * IDLE_MS); /* at rest: no hold from an earlier case */
	(void)remappr_axes_feed(stick, INPUT_ABS_X, 3500); /* pushed to a corner */
	(void)remappr_axes_feed(stick, INPUT_ABS_Y, 3500);
	k_msleep(5);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, NULL);

	/* Held steady (noise only) well past the sleep timeout. */
	noise(3500, 2 * SLEEP_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_IDLE,
		      "held off centre: idle, not asleep");
	zassert_ok(pm_device_state_get(stick, &st));
	zassert_equal(st, PM_DEVICE_STATE_ACTIVE, "a deflected stick keeps sampling");

	/* Letting go is activity, and the clock then runs to sleep. */
	(void)remappr_axes_feed(stick, INPUT_ABS_X, CENTRE);
	(void)remappr_axes_feed(stick, INPUT_ABS_Y, CENTRE);
	k_msleep(5);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, "letting go counts");
	noise(CENTRE, SLEEP_MS + IDLE_MS);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_SLEEP, "at rest it sleeps");
	zassert_ok(pm_device_state_get(stick, &st));
	zassert_equal(st, PM_DEVICE_STATE_SUSPENDED, NULL);

	remappr_power_svc_activity(); /* wake for the cases after */
	k_msleep(5);
	zassert_equal(remappr_power_svc_level(), REMAPPR_POWER_ACTIVE, NULL);
}

ZTEST(axes_power, test_asleep_the_axes_stop_sampling)
{
	enum pm_device_state st;

	zassert_ok(remappr_part_power(REMAPPR_POWER_SLEEP));
	zassert_ok(pm_device_state_get(stick, &st));
	zassert_equal(st, PM_DEVICE_STATE_SUSPENDED, "asleep: suspended");

	zassert_ok(remappr_part_power(REMAPPR_POWER_IDLE));
	zassert_ok(pm_device_state_get(stick, &st));
	zassert_equal(st, PM_DEVICE_STATE_ACTIVE, "idle: still sampling");

	zassert_ok(remappr_part_power(REMAPPR_POWER_IDLE), "already resumed is fine");
}
