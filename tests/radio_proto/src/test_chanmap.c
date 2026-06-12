/*
 * Channel map + hop-on-failure (§16): windowed PER verdicts, the swap with
 * the pool, map_gen bumps, hop-sequence lookup and beacon fill.
 * Pure logic, native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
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

ZTEST(radio_chanmap, test_hop_on_sustained_failure)
{
	struct remappr_chanmap m;

	init_map(&m);

	/* Fill channel 14's window at 100% failure -> swapped for pool[0]
	 * (50), and 14 goes to the BACK of the pool. */
	bool changed = false;

	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		changed = remappr_chanmap_record(&m, 14U, false);
	}
	zassert_true(changed);
	zassert_equal(m.map[2], 50U);
	zassert_equal(m.map_gen, 1U);
	zassert_equal(m.pool_count, 4U);
	zassert_equal(m.pool[3], 14U);
	zassert_equal(m.pool[0], 56U);

	/* Results for the swapped-out channel are now stale no-ops. */
	zassert_false(remappr_chanmap_record(&m, 14U, false));
}

ZTEST(radio_chanmap, test_good_channel_survives_verdict)
{
	struct remappr_chanmap m;

	init_map(&m);

	/* 25% default threshold: a window at exactly 25% failures stays. */
	uint16_t fails = (uint16_t)(REMAPPR_CHANMAP_WINDOW_DEFAULT / 4U);

	for (uint16_t i = 0; i < fails; i++) {
		zassert_false(remappr_chanmap_record(&m, 8U, false));
	}
	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT - fails; i++) {
		zassert_false(remappr_chanmap_record(&m, 8U, true));
	}
	zassert_equal(m.map_gen, 0U);
	zassert_equal(m.map[1], 8U);

	/* The window reset after the verdict — the next window judges fresh
	 * traffic, so a now-failing channel still gets caught. */
	bool changed = false;

	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		changed = remappr_chanmap_record(&m, 8U, false);
	}
	zassert_true(changed);
	zassert_equal(m.map_gen, 1U);
}

ZTEST(radio_chanmap, test_no_pool_no_hop)
{
	struct remappr_chanmap m;

	/* All 12 allowed channels in the map -> empty pool -> never hops. */
	zassert_equal(remappr_chanmap_init(&m, NULL, allowed,
					   ARRAY_SIZE(allowed), 12U),
		      REMAPPR_RP_OK);
	zassert_equal(m.pool_count, 0U);

	for (uint16_t i = 0; i < 4U * REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		zassert_false(remappr_chanmap_record(&m, allowed[0], false));
	}
	zassert_equal(m.map_gen, 0U);
}

ZTEST(radio_chanmap, test_fill_beacon)
{
	struct remappr_chanmap m;
	struct remappr_radio_beacon b = {
		.epoch_us = 1234U,
		.ack_bitmap = 0x80U,
	};

	init_map(&m);
	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		remappr_chanmap_record(&m, 2U, false);
	}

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
