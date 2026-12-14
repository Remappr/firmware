/*
 * Power levels: the idle clock deepens ACTIVE -> IDLE -> SLEEP -> OFF by its
 * timeouts, activity brings it back, 0 skips a level, external power holds it
 * ACTIVE. Pure logic, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <dt-bindings/remappr/sensor.h>
#include <remappr/power.h>

ZTEST_SUITE(power, NULL, NULL, NULL, NULL, NULL);

static const struct remappr_power_timeouts t3 = {
	.idle_ms = 5000U, .sleep_ms = 300000U, .off_ms = 7200000U,
};

ZTEST(power, test_defaults)
{
	struct remappr_power p;

	remappr_power_init(&p, NULL, 1000U);
	zassert_equal(p.t.idle_ms, REMAPPR_POWER_IDLE_MS_DEFAULT);
	zassert_equal(p.t.sleep_ms, REMAPPR_POWER_SLEEP_MS_DEFAULT);
	zassert_equal(p.t.off_ms, 0U, "never off by default");
	zassert_equal(p.level, REMAPPR_POWER_ACTIVE);
}

ZTEST(power, test_deepens_by_timeouts)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	zassert_equal(remappr_power_tick(&p, 4999U), REMAPPR_POWER_ACTIVE);
	zassert_equal(remappr_power_next_ms(&p, 4999U), 1U);
	zassert_equal(remappr_power_tick(&p, 5000U), REMAPPR_POWER_IDLE);
	zassert_equal(remappr_power_next_ms(&p, 5000U), 295000U);
	zassert_equal(remappr_power_tick(&p, 300000U), REMAPPR_POWER_SLEEP);
	zassert_equal(remappr_power_tick(&p, 7200000U), REMAPPR_POWER_OFF);
	zassert_equal(remappr_power_next_ms(&p, 7200000U), UINT32_MAX, "deepest");
}

ZTEST(power, test_late_tick_jumps_levels)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	zassert_equal(remappr_power_tick(&p, 400000U), REMAPPR_POWER_SLEEP,
		      "a late tick lands on the level due, skipping IDLE");
}

ZTEST(power, test_activity_wakes)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	(void)remappr_power_tick(&p, 300000U);
	zassert_equal(remappr_power_activity(&p, 300100U), REMAPPR_POWER_ACTIVE);
	zassert_equal(remappr_power_tick(&p, 305000U), REMAPPR_POWER_ACTIVE,
		      "the clock restarted at the activity");
	zassert_equal(remappr_power_tick(&p, 305100U), REMAPPR_POWER_IDLE);
}

ZTEST(power, test_zero_skips_level)
{
	struct remappr_power p;
	const struct remappr_power_timeouts no_idle = {.idle_ms = 0U, .sleep_ms = 1000U};

	remappr_power_init(&p, &no_idle, 0U);
	zassert_equal(remappr_power_tick(&p, 999U), REMAPPR_POWER_ACTIVE);
	zassert_equal(remappr_power_tick(&p, 1000U), REMAPPR_POWER_SLEEP);
	zassert_equal(remappr_power_tick(&p, 100000000U), REMAPPR_POWER_SLEEP, "off = never");

	const struct remappr_power_timeouts none = {0};

	remappr_power_init(&p, &none, 0U);
	zassert_equal(remappr_power_tick(&p, 100000000U), REMAPPR_POWER_ACTIVE);
	zassert_equal(remappr_power_next_ms(&p, 0U), UINT32_MAX);
}

ZTEST(power, test_external_power_holds_active)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	(void)remappr_power_tick(&p, 6000U);
	zassert_equal(remappr_power_set_external(&p, true, 6000U), REMAPPR_POWER_ACTIVE,
		      "plugging in wakes");
	zassert_equal(remappr_power_tick(&p, 10000000U), REMAPPR_POWER_ACTIVE, "no timers on USB");
	zassert_equal(remappr_power_next_ms(&p, 10000000U), UINT32_MAX);

	(void)remappr_power_set_external(&p, false, 20000000U);
	zassert_equal(remappr_power_tick(&p, 20004999U), REMAPPR_POWER_ACTIVE,
		      "unplugged: the idle clock starts at the unplug");
	zassert_equal(remappr_power_tick(&p, 20005000U), REMAPPR_POWER_IDLE);
}

ZTEST(power, test_held_input_stops_at_idle)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	remappr_power_set_held(&p, true);
	zassert_equal(remappr_power_tick(&p, 5000U), REMAPPR_POWER_IDLE, "idle still follows");
	zassert_equal(remappr_power_next_ms(&p, 5000U), UINT32_MAX, "nothing deeper is due");
	zassert_equal(remappr_power_tick(&p, 7200000U), REMAPPR_POWER_IDLE,
		      "no sleep or off while held");

	/* The release is activity: the clock runs from it. */
	remappr_power_set_held(&p, false);
	zassert_equal(remappr_power_activity(&p, 7200000U), REMAPPR_POWER_ACTIVE);
	zassert_equal(remappr_power_next_ms(&p, 7200000U), 5000U);
	zassert_equal(remappr_power_tick(&p, 7500000U), REMAPPR_POWER_SLEEP);
}

ZTEST(power, test_clock_wraps)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, UINT32_MAX - 1000U);
	zassert_equal(remappr_power_tick(&p, 3999U), REMAPPR_POWER_IDLE,
		      "u32 ms wrap: 5000 ms after the start");
}

ZTEST(power, test_output_pct)
{
	const uint8_t off = REMAPPR_SENSOR_SLEEP_OFF;
	const uint8_t dim = REMAPPR_SENSOR_SLEEP_DIM;
	const uint8_t on = REMAPPR_SENSOR_SLEEP_ON;

	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_ACTIVE, off, 20U), 100U);
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_IDLE, off, 20U), 100U,
		      "idle leaves outputs as they are");
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_SLEEP, off, 20U), 0U);
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_SLEEP, dim, 20U), 20U);
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_SLEEP, dim, 250U), 100U, "clamped");
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_SLEEP, on, 20U), 100U);
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_SLEEP, 7U, 20U), 0U,
		      "unknown mode is dark");
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_OFF, on, 20U), 0U, "off is dark");
}

ZTEST(power, test_output_settings)
{
	struct remappr_power_output o;
	int32_t v;

	remappr_power_output_init(&o);
	zassert_ok(remappr_power_output_get(&o, REMAPPR_SENSOR_SLEEP_MODE, &v));
	zassert_equal(v, REMAPPR_SENSOR_SLEEP_OFF, "dark in sleep by default");
	zassert_ok(remappr_power_output_get(&o, REMAPPR_SENSOR_SLEEP_DIM_PCT, &v));
	zassert_equal(v, 20);

	zassert_ok(remappr_power_output_set(&o, REMAPPR_SENSOR_SLEEP_MODE, REMAPPR_SENSOR_SLEEP_DIM));
	zassert_ok(remappr_power_output_set(&o, REMAPPR_SENSOR_SLEEP_DIM_PCT, 35));
	zassert_equal(remappr_power_output_pct(REMAPPR_POWER_SLEEP, o.mode, o.dim_pct), 35U);

	zassert_equal(remappr_power_output_set(&o, REMAPPR_SENSOR_SLEEP_DIM_PCT, 0), -EINVAL);
	zassert_equal(remappr_power_output_set(&o, REMAPPR_SENSOR_SLEEP_MODE, 3), -EINVAL);
	zassert_equal(remappr_power_output_get(&o, REMAPPR_SENSOR_RESOLUTION, &v), -EINVAL);
}

/* Cluster power (§5.8): a follower takes its leader's level, own input keeps it
 * ACTIVE for the grace, external power does not override it. */
ZTEST(power, test_follow_leader)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	(void)remappr_power_set_external(&p, true, 0U);
	remappr_power_set_leader(&p, REMAPPR_POWER_SLEEP, 500U, 10000U);
	zassert_equal(remappr_power_tick(&p, 10000U), REMAPPR_POWER_SLEEP,
		      "follows past external power");
	zassert_equal(remappr_power_next_ms(&p, 10000U), UINT32_MAX);

	(void)remappr_power_activity(&p, 10100U);
	zassert_equal(remappr_power_tick(&p, 10100U), REMAPPR_POWER_ACTIVE, "own input wakes");
	zassert_equal(remappr_power_next_ms(&p, 10100U), 500U, "grace end is due");
	zassert_equal(remappr_power_tick(&p, 10599U), REMAPPR_POWER_ACTIVE);
	zassert_equal(remappr_power_tick(&p, 10600U), REMAPPR_POWER_SLEEP,
		      "a stale leader level wins after the grace");

	remappr_power_set_leader(&p, REMAPPR_POWER_IDLE, 500U, 10700U);
	zassert_equal(remappr_power_tick(&p, 10700U), REMAPPR_POWER_IDLE, "leader wakes it");
	remappr_power_set_leader(&p, 9U, 500U, 10800U);
	zassert_equal(p.leader, REMAPPR_POWER_IDLE, "not a level: ignored");
}

ZTEST(power, test_leader_gone_own_clock)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	remappr_power_set_leader(&p, REMAPPR_POWER_SLEEP, 500U, 0U);
	zassert_equal(remappr_power_tick(&p, 1000U), REMAPPR_POWER_SLEEP);
	remappr_power_set_leader(&p, REMAPPR_POWER_NO_LEADER, 0U, 2000U);
	zassert_equal(remappr_power_tick(&p, 2000U), REMAPPR_POWER_ACTIVE,
		      "own clock restarts from the hand-back");
	zassert_equal(remappr_power_tick(&p, 7000U), REMAPPR_POWER_IDLE);
}

ZTEST(power, test_cap_stops_at_sleep)
{
	struct remappr_power p;

	remappr_power_init(&p, &t3, 0U);
	remappr_power_set_cap(&p, REMAPPR_POWER_SLEEP);
	zassert_equal(remappr_power_tick(&p, 7200000U), REMAPPR_POWER_SLEEP, "no OFF under cap");
	zassert_equal(remappr_power_next_ms(&p, 7200000U), UINT32_MAX);
	remappr_power_set_cap(&p, REMAPPR_POWER_OFF);
	zassert_equal(remappr_power_tick(&p, 7200001U), REMAPPR_POWER_OFF, "cap lifted");
}
