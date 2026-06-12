/*
 * Keyboard TX policy (§15): k repeats per state change, keepalive cadence
 * when idle. The policy owns only WHEN to send — the wire seq byte is the
 * §17 session counter, stamped at seal time (tested in radio_crypto).
 * Pure logic with injected time, native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

ZTEST_SUITE(radio_kbd_tx, NULL, NULL, NULL, NULL, NULL);

ZTEST(radio_kbd_tx, test_change_arms_k_repeats)
{
	struct remappr_kbd_tx t;

	remappr_kbd_tx_init(&t, NULL);

	/* Quiet until the first change — nothing to keep alive yet. */
	zassert_false(remappr_kbd_tx_due(&t, 0U));
	zassert_false(remappr_kbd_tx_due(&t, 1000000U));

	remappr_kbd_tx_change(&t);

	for (int i = 0; i < REMAPPR_RADIO_KBD_REPEATS_DEFAULT; i++) {
		zassert_true(remappr_kbd_tx_due(&t, (uint32_t)(i * 1000)));
		remappr_kbd_tx_sent(&t, (uint32_t)(i * 1000));
	}

	/* Repeats exhausted — not due again until the keepalive period. */
	zassert_false(remappr_kbd_tx_due(&t, 3000U));
}

ZTEST(radio_kbd_tx, test_keepalive_cadence)
{
	struct remappr_kbd_tx t;

	remappr_kbd_tx_init(&t, NULL);
	remappr_kbd_tx_change(&t);
	for (int i = 0; i < REMAPPR_RADIO_KBD_REPEATS_DEFAULT; i++) {
		remappr_kbd_tx_sent(&t, 0U);
	}

	/* Idle: due exactly at the 125 Hz keepalive boundary, not before. */
	zassert_false(remappr_kbd_tx_due(&t, REMAPPR_RADIO_KEEPALIVE_US_DEFAULT - 1U));
	zassert_true(remappr_kbd_tx_due(&t, REMAPPR_RADIO_KEEPALIVE_US_DEFAULT));

	remappr_kbd_tx_sent(&t, REMAPPR_RADIO_KEEPALIVE_US_DEFAULT);
	zassert_false(remappr_kbd_tx_due(&t, REMAPPR_RADIO_KEEPALIVE_US_DEFAULT + 1U));
}

ZTEST(radio_kbd_tx, test_new_change_rearms_mid_burst)
{
	struct remappr_kbd_tx t;

	remappr_kbd_tx_init(&t, NULL);
	remappr_kbd_tx_change(&t);
	remappr_kbd_tx_sent(&t, 0U);

	/* A new change mid-burst restarts the full burst for the new state. */
	remappr_kbd_tx_change(&t);
	zassert_equal(t.pending, REMAPPR_RADIO_KBD_REPEATS_DEFAULT);
	zassert_true(remappr_kbd_tx_due(&t, 1U));
}

ZTEST(radio_kbd_tx, test_custom_config_and_wrap)
{
	const struct remappr_kbd_tx_config cfg = {
		.repeats = 1U,
		.keepalive_us = 100U,
	};
	struct remappr_kbd_tx t;

	remappr_kbd_tx_init(&t, &cfg);
	remappr_kbd_tx_change(&t);
	remappr_kbd_tx_sent(&t, 0xFFFFFFF0U); /* near the u32 wrap */

	/* Elapsed-time math survives the clock rollover. */
	zassert_false(remappr_kbd_tx_due(&t, 0xFFFFFFF0U + 99U)); /* wraps */
	zassert_true(remappr_kbd_tx_due(&t, (uint32_t)(0xFFFFFFF0U + 100U)));
}
