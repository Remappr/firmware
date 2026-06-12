/*
 * Dongle HID failsafe (§15): silent device -> all-keys-up after the timeout,
 * fire-once semantics, re-arm on traffic, clear on unbond.
 * Pure logic with injected time, native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

ZTEST_SUITE(radio_failsafe, NULL, NULL, NULL, NULL, NULL);

ZTEST(radio_failsafe, test_expiry_fires_once)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U); /* default 100 ms */

	remappr_failsafe_rx(&f, 3, 0U);
	zassert_equal(remappr_failsafe_tick(&f, 99999U), 0U);
	zassert_equal(remappr_failsafe_tick(&f, 100000U), (uint8_t)(1U << 3));
	/* Fires once per silence — no repeat reports. */
	zassert_equal(remappr_failsafe_tick(&f, 200000U), 0U);

	/* New traffic re-arms. */
	remappr_failsafe_rx(&f, 3, 200000U);
	zassert_equal(remappr_failsafe_tick(&f, 250000U), 0U);
	zassert_equal(remappr_failsafe_tick(&f, 300000U), (uint8_t)(1U << 3));
}

ZTEST(radio_failsafe, test_multiple_pipes_independent)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U);
	remappr_failsafe_rx(&f, 1, 0U);
	remappr_failsafe_rx(&f, 7, 60000U);

	/* Pipe 1 dies at 100 ms, pipe 7 stays alive (last heard 60 ms). */
	zassert_equal(remappr_failsafe_tick(&f, 100000U), (uint8_t)(1U << 1));
	zassert_equal(remappr_failsafe_tick(&f, 160000U), (uint8_t)(1U << 7));
}

ZTEST(radio_failsafe, test_clear_suppresses_release)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U);
	remappr_failsafe_rx(&f, 2, 0U);
	/* Deliberate unbond/disconnect is not a link death — no failsafe. */
	remappr_failsafe_clear(&f, 2);
	zassert_equal(remappr_failsafe_tick(&f, 500000U), 0U);
}

ZTEST(radio_failsafe, test_invalid_pipes_ignored)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 1000U);
	remappr_failsafe_rx(&f, 0, 0U); /* pairing pipe — never tracked */
	remappr_failsafe_rx(&f, 8, 0U); /* out of range */
	zassert_equal(remappr_failsafe_tick(&f, 1000000U), 0U);
}

ZTEST(radio_failsafe, test_clock_wrap)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 100000U);
	remappr_failsafe_rx(&f, 5, 0xFFFFF000U); /* near the u32 wrap */
	/* 0xFFFFF000 + 100000 wraps; elapsed math must survive it. */
	zassert_equal(remappr_failsafe_tick(&f, 0xFFFFFFFFU), 0U);
	zassert_equal(remappr_failsafe_tick(&f, 0xFFFFF000U + 100000U),
		      (uint8_t)(1U << 5));
}
