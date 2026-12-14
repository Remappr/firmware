/*
 * Dongle HID failsafe (§15): silent device -> all-keys-up after the timeout,
 * fire-once semantics, re-arm on traffic, clear on unbond. The §5.9 roster
 * mask lapses on its own longer horizon, independent of the HID mask.
 * Pure logic with injected time, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

ZTEST_SUITE(radio_failsafe, NULL, NULL, NULL, NULL, NULL);

ZTEST(radio_failsafe, test_expiry_fires_once)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U, 0U); /* defaults: 100 ms / 1.5 s */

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

	remappr_failsafe_init(&f, 0U, 0U);
	remappr_failsafe_rx(&f, 1, 0U);
	remappr_failsafe_rx(&f, 7, 60000U);

	/* Pipe 1 dies at 100 ms, pipe 7 stays alive (last heard 60 ms). */
	zassert_equal(remappr_failsafe_tick(&f, 100000U), (uint8_t)(1U << 1));
	zassert_equal(remappr_failsafe_tick(&f, 160000U), (uint8_t)(1U << 7));
}

ZTEST(radio_failsafe, test_clear_suppresses_release)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U, 0U);
	remappr_failsafe_rx(&f, 2, 0U);
	/* Deliberate unbond/disconnect is not a link death — no failsafe. */
	remappr_failsafe_clear(&f, 2);
	zassert_equal(f.roster, 0U, "clear drops the roster view too");
	zassert_equal(remappr_failsafe_tick(&f, 500000U), 0U);
}

ZTEST(radio_failsafe, test_invalid_pipes_ignored)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 1000U, 0U);
	remappr_failsafe_rx(&f, 0, 0U); /* pairing pipe — never tracked */
	remappr_failsafe_rx(&f, 8, 0U); /* out of range */
	zassert_equal(remappr_failsafe_tick(&f, 1000000U), 0U);
	zassert_equal(f.roster, 0U);
}

ZTEST(radio_failsafe, test_clock_wrap)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 100000U, 0U);
	remappr_failsafe_rx(&f, 5, 0xFFFFF000U); /* near the u32 wrap */
	/* 0xFFFFF000 + 100000 wraps; elapsed math must survive it. */
	zassert_equal(remappr_failsafe_tick(&f, 0xFFFFFFFFU), 0U);
	zassert_equal(remappr_failsafe_tick(&f, 0xFFFFF000U + 100000U),
		      (uint8_t)(1U << 5));
}

/* The §5.9 roster view outlives an HID all-keys-up flap: a >100 ms uplink gap
 * (ordinary idle RF loss, HW-measured ~1/s) trips the HID mask but must NOT
 * read as a disconnect in the node directory. Only the longer roster horizon
 * takes it offline. */
ZTEST(radio_failsafe, test_roster_survives_hid_flap)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U, 0U); /* 100 ms HID / 1.5 s roster */
	remappr_failsafe_rx(&f, 3, 0U);

	/* HID failsafe trips at 100 ms; roster holds. */
	zassert_equal(remappr_failsafe_tick(&f, 100000U), (uint8_t)(1U << 3));
	zassert_equal(f.alive, 0U, "HID mask tripped");
	zassert_equal(f.roster, (uint8_t)(1U << 3), "roster rides the gap out");

	/* Traffic resumes inside the roster horizon: both views re-arm, and the
	 * roster never dropped in between. */
	remappr_failsafe_rx(&f, 3, 180000U);
	zassert_equal(f.alive, (uint8_t)(1U << 3));
	zassert_equal(f.roster, (uint8_t)(1U << 3));

	/* True silence: roster lapses on its own horizon. */
	zassert_equal(remappr_failsafe_tick(&f, 180000U + 100000U),
		      (uint8_t)(1U << 3), "HID fires again");
	zassert_equal(f.roster, (uint8_t)(1U << 3), "roster still up");
	(void)remappr_failsafe_tick(&f, 180000U +
					    REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT);
	zassert_equal(f.roster, 0U, "silent past roster horizon -> offline");
}

/* A custom roster horizon is honored (config plumb-through). */
ZTEST(radio_failsafe, test_roster_custom_horizon)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U, 300000U);
	remappr_failsafe_rx(&f, 2, 0U);
	(void)remappr_failsafe_tick(&f, 299999U);
	zassert_equal(f.roster, (uint8_t)(1U << 2));
	(void)remappr_failsafe_tick(&f, 300000U);
	zassert_equal(f.roster, 0U);
}

ZTEST(radio_failsafe, test_set_timeouts_keeps_state)
{
	struct remappr_failsafe f;

	remappr_failsafe_init(&f, 0U, 0U);
	remappr_failsafe_rx(&f, 2, 0U);

	/* A new config lengthens the failsafe to 300 ms mid-run: pipe 2 stays
	 * alive (not forgotten) and expires on the new horizon. */
	remappr_failsafe_set_timeouts(&f, 300000U, 0U);
	zassert_equal(f.roster_live_us, REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT,
		      "0 keeps the default");
	zassert_equal(remappr_failsafe_tick(&f, 299999U), 0U);
	zassert_equal(remappr_failsafe_tick(&f, 300000U), (uint8_t)(1U << 2));
	zassert_true((f.roster & (1U << 2)) != 0U, "roster bit survives");
}
