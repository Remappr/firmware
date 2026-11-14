/*
 * A battery stick idles (audit 2026-11 #2): the power service ignores the
 * axes' own events, ADC noise inside the activity band is not activity, a real
 * move is, and asleep the axes stop sampling.
 *
 * SPDX-License-Identifier: Apache-2.0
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

#define IDLE_MS 100

static const struct device *const stick = DEVICE_DT_GET(DT_NODELABEL(stick));

static void *power_setup(void)
{
	const struct remappr_power_settings s = {
		.set = REMAPPR_POWER_SET_IDLE | REMAPPR_POWER_SET_SLEEP | REMAPPR_POWER_SET_OFF,
		.t = {.idle_ms = IDLE_MS, .sleep_ms = 0U, .off_ms = 0U},
	};

	remappr_power_svc_apply(&s);
	zassert_ok(remappr_power_svc_start());
	return NULL;
}

ZTEST_SUITE(axes_power, NULL, power_setup, NULL, NULL, NULL);

/* Feed noise around @p at on both inputs for @p ms. */
static void noise(int32_t at, uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 10U) {
		const int32_t d = ((t / 10U) % 3U) * 8 - 8; /* -8, 0, +8 */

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
