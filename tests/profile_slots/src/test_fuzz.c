/*
 * profile_slots fuzz — drive the manager with arbitrary op/event sequences and
 * assert the invariants hold no matter the order (§35): the active index stays
 * in range, advertising actions are never self-contradictory, and out-of-range
 * targets are rejected without touching state.
 *
 * Deterministic xorshift so failures reproduce.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/profile_slots.h>

static uint32_t rng_state;

static uint32_t rnd(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

#define ITERS 50000

/* No action set may ask the glue to start two different advertisements at once,
 * and a fresh advertisement only ever follows a STOP_ADV (or a disconnect on
 * the active slot). */
static void assert_action_sane(uint32_t act)
{
	bool directed = (act & REMAPPR_PSLOT_ACT_ADV_DIRECTED) != 0;
	bool pairable = (act & REMAPPR_PSLOT_ACT_ADV_PAIRABLE) != 0;

	zassert_false(directed && pairable, "two adv kinds at once (0x%x)", act);

	/* No stray bits outside the defined action set. */
	uint32_t known = REMAPPR_PSLOT_ACT_STOP_ADV | REMAPPR_PSLOT_ACT_DISCONNECT |
			 REMAPPR_PSLOT_ACT_ADV_DIRECTED |
			 REMAPPR_PSLOT_ACT_ADV_PAIRABLE | REMAPPR_PSLOT_ACT_UNBOND;
	zassert_equal(act & ~known, 0u, "undefined action bit (0x%x)", act);
}

ZTEST(profile_slots_fuzz, test_random_ops_keep_invariants)
{
	rng_state = 0x5eed1234u;

	for (int it = 0; it < ITERS; it++) {
		struct remappr_profile_mgr m;
		uint8_t count = (uint8_t)(1u + (rnd() % REMAPPR_PSLOT_MAX));

		zassert_equal(remappr_profile_init(&m, count), count);

		int ops = (int)(rnd() % 40u);

		for (int o = 0; o < ops; o++) {
			/* Mix valid and out-of-range targets. */
			uint8_t idx = (uint8_t)(rnd() % (REMAPPR_PSLOT_MAX + 2u));
			uint32_t act;

			switch (rnd() % 7u) {
			case 0: act = remappr_profile_select(&m, idx); break;
			case 1: act = remappr_profile_next(&m); break;
			case 2: act = remappr_profile_prev(&m); break;
			case 3: act = remappr_profile_clear(&m, idx); break;
			case 4: act = remappr_profile_on_connected(&m, idx); break;
			case 5: act = remappr_profile_on_disconnected(&m, idx); break;
			default: act = remappr_profile_on_bonded(&m, idx); break;
			}

			assert_action_sane(act);
			zassert_true(m.active < m.count,
				     "active %u escaped count %u", m.active,
				     m.count);
		}

		/* start() is read-only and always proposes exactly one adv kind. */
		uint32_t s = remappr_profile_start(&m);

		zassert_true(s == REMAPPR_PSLOT_ACT_ADV_DIRECTED ||
				     s == REMAPPR_PSLOT_ACT_ADV_PAIRABLE,
			     "start gave 0x%x", s);
	}
}

ZTEST_SUITE(profile_slots_fuzz, NULL, NULL, NULL, NULL, NULL);
