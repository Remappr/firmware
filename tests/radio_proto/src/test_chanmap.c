/*
 * Channel map (§16): windowed PER verdicts (never a swap on their own),
 * planned changes applied one slot per step, restore of a saved map,
 * hop-sequence lookup and beacon fill.
 * Pure logic, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

ZTEST_SUITE(radio_chanmap, NULL, NULL, NULL, NULL, NULL);

/* 12 allowed channels: 8 in the map, 4 in the pool. */
static const uint8_t allowed[] = {2, 8, 14, 20, 26, 32, 38, 44, 50, 56, 62, 68};

static void init_map(struct remappr_chanmap *m)
{
	zassert_equal(remappr_chanmap_init(m, NULL, allowed,
					   ARRAY_SIZE(allowed), 8U),
		      REMAPPR_RP_OK);
}

ZTEST(radio_chanmap, test_init_splits_map_and_pool)
{
	struct remappr_chanmap m;

	init_map(&m);
	zassert_equal(m.count, 8U);
	zassert_equal(m.pool_count, 4U);
	zassert_mem_equal(m.map, allowed, 8U);
	zassert_mem_equal(m.pool, &allowed[8], 4U);
	zassert_equal(m.map_gen, 0U);
	zassert_equal(m.cfg.window, REMAPPR_CHANMAP_WINDOW_DEFAULT);
	zassert_equal(m.cfg.fail_pct, REMAPPR_CHANMAP_FAIL_PCT_DEFAULT);
}

ZTEST(radio_chanmap, test_init_rejects_bad_input)
{
	struct remappr_chanmap m;
	uint8_t dup[] = {1, 2, 3, 4, 5, 6, 7, 7};
	uint8_t high[] = {1, 2, 3, 4, 5, 6, 7, 101};

	/* Too few channels for the minimum hop table. */
	zassert_equal(remappr_chanmap_init(&m, NULL, allowed, 7U, 8U),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_chanmap_init(&m, NULL, allowed,
					   ARRAY_SIZE(allowed),
					   REMAPPR_RADIO_HOP_MIN - 1U),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_chanmap_init(&m, NULL, dup, ARRAY_SIZE(dup), 8U),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_chanmap_init(&m, NULL, high, ARRAY_SIZE(high), 8U),
		      REMAPPR_RP_EINVAL);
}

ZTEST(radio_chanmap, test_hop_sequence)
{
	struct remappr_chanmap m;

	init_map(&m);
	/* One channel per beacon period, modular over the map. */
	zassert_equal(remappr_chanmap_channel_for(&m, 0U), allowed[0]);
	zassert_equal(remappr_chanmap_channel_for(&m, 7U), allowed[7]);
	zassert_equal(remappr_chanmap_channel_for(&m, 8U), allowed[0]);
	zassert_equal(remappr_chanmap_channel_for(&m, 8U * 1000U + 3U),
		      allowed[3]);
}

static void fail_window(struct remappr_chanmap *m, uint8_t ch)
{
	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		(void)remappr_chanmap_record(m, ch, false);
	}
}

static void step_all(struct remappr_chanmap *m)
{
	while (remappr_chanmap_plan_step(m)) {
	}
	zassert_false(m->plan_active);
}

ZTEST(radio_chanmap, test_verdict_never_swaps)
{
	struct remappr_chanmap m;
	bool bad = false;

	init_map(&m);
	zassert_equal(m.last_fail_pct[2], REMAPPR_CHANMAP_NO_VERDICT);
	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		bad = remappr_chanmap_record(&m, 14U, false);
	}
	zassert_true(bad, "a full failing window reads as bad");
	zassert_equal(m.last_fail_pct[2], 100U);
	zassert_equal(m.map[2], 14U, "the map stays put");
	zassert_equal(m.map_gen, 0U);
	zassert_equal(m.stats[2].fail, 0U, "window restarted");
}

ZTEST(radio_chanmap, test_good_channel_verdict)
{
	struct remappr_chanmap m;

	init_map(&m);

	/* 25% default threshold: a window at exactly 25% failures is good. */
	uint16_t fails = (uint16_t)(REMAPPR_CHANMAP_WINDOW_DEFAULT / 4U);

	for (uint16_t i = 0; i < fails; i++) {
		zassert_false(remappr_chanmap_record(&m, 8U, false));
	}
	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT - fails; i++) {
		zassert_false(remappr_chanmap_record(&m, 8U, true));
	}
	zassert_equal(m.last_fail_pct[1], 25U);
	zassert_equal(remappr_chanmap_plan_bad(&m), 0, "nothing bad to plan");
	zassert_false(m.plan_active);
}

ZTEST(radio_chanmap, test_plan_bad_one_slot_per_step)
{
	struct remappr_chanmap m;

	init_map(&m);
	fail_window(&m, 14U); /* slot 2 */
	fail_window(&m, 38U); /* slot 6 */

	zassert_equal(remappr_chanmap_plan_bad(&m), 2);
	zassert_true(m.plan_active);
	zassert_equal(remappr_chanmap_plan_bad(&m), REMAPPR_RP_EINVAL,
		      "one plan at a time");
	zassert_equal(m.map_gen, 0U, "planning changes nothing yet");

	zassert_true(remappr_chanmap_plan_step(&m));
	zassert_equal(m.map[2], 50U, "best pool channel first");
	zassert_equal(m.map[6], 38U, "one slot per step");
	zassert_equal(m.map_gen, 1U);
	zassert_equal(m.last_fail_pct[2], REMAPPR_CHANMAP_NO_VERDICT);

	zassert_true(remappr_chanmap_plan_step(&m));
	zassert_equal(m.map[6], 56U);
	zassert_equal(m.map_gen, 2U);
	zassert_false(remappr_chanmap_plan_step(&m));
	zassert_false(m.plan_active);

	/* Dropped channels went to the back of the pool, in order. */
	zassert_equal(m.pool_count, 4U);
	zassert_equal(m.pool[0], 62U);
	zassert_equal(m.pool[1], 68U);
	zassert_equal(m.pool[2], 14U);
	zassert_equal(m.pool[3], 38U);
}

ZTEST(radio_chanmap, test_plan_list_keeps_slots)
{
	struct remappr_chanmap m;
	/* Drop 8 and 32, add 62 and 50; the rest stay where they are. */
	const uint8_t list[] = {62, 2, 14, 20, 26, 38, 44, 50};

	init_map(&m);
	zassert_equal(remappr_chanmap_plan_list(&m, list, ARRAY_SIZE(list)), 2);
	step_all(&m);

	const uint8_t want[] = {2, 62, 14, 20, 26, 50, 38, 44};

	zassert_mem_equal(m.map, want, sizeof(want));
	zassert_equal(m.map_gen, 2U);
	zassert_equal(m.pool_count, 4U);
}

ZTEST(radio_chanmap, test_plan_list_rejects)
{
	struct remappr_chanmap m;
	const uint8_t short_list[] = {2, 8, 14, 20, 26, 32, 38};
	const uint8_t dup[] = {2, 2, 14, 20, 26, 32, 38, 44};
	const uint8_t foreign[] = {3, 8, 14, 20, 26, 32, 38, 44};

	init_map(&m);
	zassert_equal(remappr_chanmap_plan_list(&m, short_list, 7U), REMAPPR_RP_EINVAL);
	zassert_equal(remappr_chanmap_plan_list(&m, dup, 8U), REMAPPR_RP_EINVAL);
	zassert_equal(remappr_chanmap_plan_list(&m, foreign, 8U), REMAPPR_RP_EINVAL,
		      "only the map + pool channels");
	zassert_equal(remappr_chanmap_plan_list(&m, allowed, 8U), 0, "same map: no plan");
	zassert_false(m.plan_active);
}

ZTEST(radio_chanmap, test_no_pool_no_plan)
{
	struct remappr_chanmap m;

	/* All 12 allowed channels in the map -> empty pool -> nothing to swap in. */
	zassert_equal(remappr_chanmap_init(&m, NULL, allowed,
					   ARRAY_SIZE(allowed), 12U),
		      REMAPPR_RP_OK);
	fail_window(&m, allowed[0]);
	zassert_equal(remappr_chanmap_plan_bad(&m), 0);
	zassert_equal(m.map_gen, 0U);
}

ZTEST(radio_chanmap, test_restore)
{
	struct remappr_chanmap m;
	const uint8_t map[] = {50, 8, 14, 20, 26, 32, 38, 44};
	const uint8_t pool[] = {56, 62, 68, 2};
	const uint8_t foreign_pool[] = {56, 62, 68, 3};

	init_map(&m);
	zassert_equal(remappr_chanmap_restore(&m, map, 8U, 7U, foreign_pool, 4U),
		      REMAPPR_RP_EINVAL, "a channel this dongle does not hold");
	zassert_equal(remappr_chanmap_restore(&m, map, 8U, 7U, pool, 3U),
		      REMAPPR_RP_EINVAL, "a channel missing");
	zassert_equal(remappr_chanmap_restore(&m, map, 8U, 7U, map, 4U),
		      REMAPPR_RP_EINVAL, "a repeat");
	zassert_mem_equal(m.map, allowed, 8U, "a refused restore changes nothing");

	zassert_equal(remappr_chanmap_restore(&m, map, 8U, 7U, pool, 4U), REMAPPR_RP_OK);
	zassert_mem_equal(m.map, map, 8U);
	zassert_mem_equal(m.pool, pool, 4U);
	zassert_equal(m.map_gen, 7U);
}

ZTEST(radio_chanmap, test_fill_beacon)
{
	struct remappr_chanmap m;
	struct remappr_radio_beacon b = {
		.epoch_us = 1234U,
		.ack_bitmap = 0x80U,
	};

	init_map(&m);
	fail_window(&m, 2U);
	zassert_equal(remappr_chanmap_plan_bad(&m), 1);
	step_all(&m);

	remappr_chanmap_fill_beacon(&m, &b);
	zassert_equal(b.ch_count, 8U);
	zassert_equal(b.map_gen, 1U);
	zassert_mem_equal(b.channels, m.map, m.count);
	/* fill_beacon touches only the map fields. */
	zassert_equal(b.epoch_us, 1234U);
	zassert_equal(b.ack_bitmap, 0x80U);

	/* And the result encodes cleanly. */
	uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX];

	zassert_true(remappr_radio_beacon_encode(&b, wire, sizeof(wire)) > 0);
}
