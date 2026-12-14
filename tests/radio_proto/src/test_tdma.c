/*
 * TDMA tick grid (§15): the default grid's ownership layout, slot-wait
 * worst cases from the plan, next-slot math and grid validation.
 * Pure logic, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

ZTEST_SUITE(radio_tdma, NULL, NULL, NULL, NULL, NULL);

ZTEST(radio_tdma, test_default_grid_layout)
{
	const struct remappr_tdma_config *c = &remappr_tdma_default;

	zassert_equal(remappr_tdma_validate(c), REMAPPR_RP_OK);
	zassert_equal(remappr_tdma_period_us(c), 4000U);

	/* The §15 layout: beacon at 0, keyboard at 6/14/22/30 (1 ms cadence),
	 * contention last, mouse everywhere else. */
	int mouse = 0, kbd = 0;

	for (uint8_t t = 0; t < c->ticks; t++) {
		enum remappr_tdma_owner o = remappr_tdma_owner_of(c, t);

		if (t == 0U) {
			zassert_equal(o, REMAPPR_TDMA_BEACON);
		} else if (t == 31U) {
			zassert_equal(o, REMAPPR_TDMA_CONTENTION);
		} else if (t == 6U || t == 14U || t == 22U || t == 30U) {
			zassert_equal(o, REMAPPR_TDMA_KEYBOARD);
		} else {
			zassert_equal(o, REMAPPR_TDMA_MOUSE);
		}
		mouse += (o == REMAPPR_TDMA_MOUSE);
		kbd += (o == REMAPPR_TDMA_KEYBOARD);
	}
	zassert_equal(mouse, 26);
	zassert_equal(kbd, 4);
}

ZTEST(radio_tdma, test_worst_case_waits_match_plan)
{
	const struct remappr_tdma_config *c = &remappr_tdma_default;
	uint32_t worst_kbd = 0U, worst_mouse = 0U;

	/* Scan every µs phase of one period and measure the wait to the next
	 * owned slot — the grid component of the §10/§15 worst-case latency
	 * budget (the plan's ≈1.2 ms / ≈0.3 ms add frame airtime on top). */
	for (uint32_t now = 0; now < remappr_tdma_period_us(c); now++) {
		uint32_t slot;

		zassert_equal(remappr_tdma_next_slot(c, REMAPPR_TDMA_KEYBOARD,
						     now, &slot),
			      REMAPPR_RP_OK);
		zassert_true(slot >= now);
		if (slot - now > worst_kbd) {
			worst_kbd = slot - now;
		}

		zassert_equal(remappr_tdma_next_slot(c, REMAPPR_TDMA_MOUSE,
						     now, &slot),
			      REMAPPR_RP_OK);
		if (slot - now > worst_mouse) {
			worst_mouse = slot - now;
		}
	}
	/* Keyboard slots are 1 ms apart -> worst wait one µs short of the
	 * cadence (a slot starting exactly at `now` still counts). */
	zassert_equal(worst_kbd, 999U);
	/* Mouse: the longest run of foreign ticks is 30 (kbd), 31
	 * (contention), 0 (beacon) — just after tick 29 starts, the next
	 * mouse slot is next period's tick 1: 4 ticks - 1 µs. */
	zassert_equal(worst_mouse, 499U);
}

ZTEST(radio_tdma, test_next_slot_alignment)
{
	const struct remappr_tdma_config *c = &remappr_tdma_default;
	uint32_t slot;

	/* Exactly on an owned tick boundary -> that very tick. */
	zassert_equal(remappr_tdma_next_slot(c, REMAPPR_TDMA_KEYBOARD,
					     6U * 125U, &slot),
		      REMAPPR_RP_OK);
	zassert_equal(slot, 6U * 125U);

	/* One µs into it -> the next keyboard tick. */
	zassert_equal(remappr_tdma_next_slot(c, REMAPPR_TDMA_KEYBOARD,
					     6U * 125U + 1U, &slot),
		      REMAPPR_RP_OK);
	zassert_equal(slot, 14U * 125U);

	/* Beacon comes once per period, at the period boundary. */
	zassert_equal(remappr_tdma_next_slot(c, REMAPPR_TDMA_BEACON, 1U, &slot),
		      REMAPPR_RP_OK);
	zassert_equal(slot, 4000U);

	/* Works across many periods, not just the first. */
	uint32_t base = 17U * 4000U;

	zassert_equal(remappr_tdma_next_slot(c, REMAPPR_TDMA_CONTENTION,
					     base + 1U, &slot),
		      REMAPPR_RP_OK);
	zassert_equal(slot, base + 31U * 125U);
}

ZTEST(radio_tdma, test_2mbps_grid_is_the_same_shape)
{
	/* The 2 Mbps cap (§15): same grid, tick_us doubled -> 4 kHz mouse. */
	struct remappr_tdma_config c = remappr_tdma_default;

	c.tick_us = 250U;
	zassert_equal(remappr_tdma_validate(&c), REMAPPR_RP_OK);
	zassert_equal(remappr_tdma_period_us(&c), 8000U);
}

ZTEST(radio_tdma, test_validate_rejects_collisions)
{
	struct remappr_tdma_config c = remappr_tdma_default;

	zassert_equal(remappr_tdma_validate(NULL), REMAPPR_RP_EINVAL);

	c = remappr_tdma_default;
	c.tick_us = 0U;
	zassert_equal(remappr_tdma_validate(&c), REMAPPR_RP_EINVAL);

	/* Keyboard phase 0 would collide with the beacon. */
	c = remappr_tdma_default;
	c.kbd_phase = 0U;
	zassert_equal(remappr_tdma_validate(&c), REMAPPR_RP_EINVAL);

	/* A phase that lands on the contention tick is rejected:
	 * ticks=32, kbd_every=8 -> last tick 31 has phase 7. */
	c = remappr_tdma_default;
	c.kbd_phase = 7U;
	zassert_equal(remappr_tdma_validate(&c), REMAPPR_RP_EINVAL);

	c = remappr_tdma_default;
	c.kbd_phase = c.kbd_every; /* phase must be < cadence */
	zassert_equal(remappr_tdma_validate(&c), REMAPPR_RP_EINVAL);
}
