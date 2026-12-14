/*
 * Time-sync (§23) tests: PTP offset/delay computation (incl. clock wrap),
 * SYNC_REQ/SYNC_RESP serde with golden vectors, the EMA filter, best-delay
 * tracking, and hop-by-hop root-offset chaining.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_timesync.h>

/* ---- offset / delay computation ------------------------------------------ */

ZTEST(timesync, test_compute_basic)
{
	/* Construct stamps for a known offset o = parent-child = 90, one-way
	 * delay d = 5:  t2-t1 = o+d = 95,  t3-t4 = o-d = 85. */
	struct remappr_sync_sample s;

	zassert_equal(remappr_timesync_compute(0, 95, 200, 115, &s),
		      REMAPPR_NP_OK);
	zassert_equal(s.offset_us, 90, "offset");
	zassert_equal(s.delay_us, 5, "delay");

	zassert_equal(remappr_timesync_compute(0, 0, 0, 0, NULL),
		      REMAPPR_NP_EINVAL);
}

ZTEST(timesync, test_compute_negative_offset)
{
	/* Child ahead of parent: o = -40, d = 10 -> t2-t1=-30, t3-t4=-50. */
	struct remappr_sync_sample s;

	zassert_equal(remappr_timesync_compute(1000, 970, 2000, 2050, &s),
		      REMAPPR_NP_OK);
	zassert_equal(s.offset_us, -40, "offset");
	zassert_equal(s.delay_us, 10, "delay");
}

ZTEST(timesync, test_compute_wraps_clock)
{
	/* t1/t2 straddle the u32 wrap; wrap-safe diffs must still give o=90,d=5. */
	uint32_t t1 = 0xFFFFFFF0u;
	uint32_t t2 = t1 + 95u;          /* wraps past 2^32 */
	uint32_t t3 = 0x00000064u;
	uint32_t t4 = t3 - 85u;          /* wraps below 0 */
	struct remappr_sync_sample s;

	zassert_equal(remappr_timesync_compute(t1, t2, t3, t4, &s), REMAPPR_NP_OK);
	zassert_equal(s.offset_us, 90, "offset across wrap");
	zassert_equal(s.delay_us, 5, "delay across wrap");
}

/* ---- serde + golden ------------------------------------------------------ */

ZTEST(timesync, test_sync_req_serde_golden)
{
	struct remappr_sync_req r = {.t1 = 0x01020304};
	const uint8_t golden[] = {0x04, 0x03, 0x02, 0x01};
	uint8_t buf[8];
	int n = remappr_sync_req_encode(&r, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_SYNC_REQ_WIRE);
	zassert_mem_equal(buf, golden, sizeof(golden), "req bytes");

	struct remappr_sync_req back;
	zassert_equal(remappr_sync_req_decode(buf, (size_t)n, &back),
		      REMAPPR_NP_OK);
	zassert_equal(back.t1, r.t1);
	zassert_equal(remappr_sync_req_decode(buf, 3, &back),
		      REMAPPR_NP_ETOOSHORT);
}

ZTEST(timesync, test_sync_resp_serde_golden)
{
	struct remappr_sync_resp r = {
		.t1 = 0x01020304, .t2 = 0x05060708, .t3 = 0x090A0B0C,
		.parent_root_offset = 0x0D0E0F10,
	};
	const uint8_t golden[] = {
		0x04, 0x03, 0x02, 0x01, 0x08, 0x07, 0x06, 0x05,
		0x0C, 0x0B, 0x0A, 0x09, 0x10, 0x0F, 0x0E, 0x0D,
	};
	uint8_t buf[24];
	int n = remappr_sync_resp_encode(&r, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_SYNC_RESP_WIRE);
	zassert_mem_equal(buf, golden, sizeof(golden), "resp bytes");

	struct remappr_sync_resp back;
	zassert_equal(remappr_sync_resp_decode(buf, (size_t)n, &back),
		      REMAPPR_NP_OK);
	zassert_equal(back.t1, r.t1);
	zassert_equal(back.t2, r.t2);
	zassert_equal(back.t3, r.t3);
	zassert_equal(back.parent_root_offset, r.parent_root_offset);
	zassert_equal(remappr_sync_resp_decode(buf, 15, &back),
		      REMAPPR_NP_ETOOSHORT);
	zassert_equal(remappr_sync_resp_encode(&r, buf, 8), REMAPPR_NP_ENOSPC);
}

/* ---- filter + chaining --------------------------------------------------- */

ZTEST(timesync, test_filter_first_sample_direct_then_ema)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	zassert_false(ts.synced, "starts unsynced");

	/* First sample applies directly. */
	struct remappr_sync_sample s0 = {.offset_us = 0, .delay_us = 5};
	remappr_timesync_update(&ts, &s0, 0);
	zassert_true(ts.synced);
	zassert_equal(ts.offset_to_parent, 0);

	/* Second sample: EMA alpha=1/4 -> 0 + (100-0)/4 = 25. */
	struct remappr_sync_sample s1 = {.offset_us = 100, .delay_us = 6};
	remappr_timesync_update(&ts, &s1, 0);
	zassert_equal(ts.offset_to_parent, 25, "EMA step");

	/* Converges toward 100 over more samples. */
	for (int i = 0; i < 40; i++) {
		remappr_timesync_update(&ts, &s1, 0);
	}
	zassert_within(ts.offset_to_parent, 100, 2, "EMA converges");
}

ZTEST(timesync, test_best_delay_tracks_minimum)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	struct remappr_sync_sample a = {.offset_us = 10, .delay_us = 5};
	struct remappr_sync_sample b = {.offset_us = 10, .delay_us = 3};
	struct remappr_sync_sample c = {.offset_us = 10, .delay_us = 8};

	remappr_timesync_update(&ts, &a, 0);
	remappr_timesync_update(&ts, &b, 0);
	remappr_timesync_update(&ts, &c, 0);
	zassert_equal(ts.best_delay, 3, "best delay is the minimum seen");
	zassert_equal(ts.delay_to_parent, 8, "last delay is the latest sample");
}

ZTEST(timesync, test_root_offset_chains)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	/* offset to parent = 90; parent is +200 from root -> we are +290 from root. */
	struct remappr_sync_sample s = {.offset_us = 90, .delay_us = 4};
	remappr_timesync_update(&ts, &s, 200);
	zassert_equal(ts.offset_to_parent, 90);
	zassert_equal(ts.root_offset, 290, "chained root offset");

	/* Local 1 MHz stamp -> root domain. */
	zassert_equal(remappr_timesync_to_root(&ts, 10), 300u);
}

/* ---- §5.2 delay gate ----------------------------------------------------- */

ZTEST(timesync, test_delay_gate_first_sample_seeds_floor)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	/* No floor yet: even a large delay is taken so the filter can converge. */
	struct remappr_sync_sample s = {.offset_us = 42, .delay_us = 5000};

	zassert_true(remappr_timesync_update(&ts, &s, 0), "first sample taken");
	zassert_true(ts.synced);
	zassert_equal(ts.offset_to_parent, 42);
	zassert_equal(ts.best_delay, 5000, "first sample seeds the floor");
}

ZTEST(timesync, test_delay_gate_rejects_negative_delay)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	/* Inconsistent stamps (clock ran backwards) -> negative delay -> rejected;
	 * as the first sample this leaves the filter unsynced and untouched. */
	struct remappr_sync_sample bad = {.offset_us = 999, .delay_us = -3};

	zassert_false(remappr_timesync_update(&ts, &bad, 0), "negative delay gated");
	zassert_false(ts.synced, "rejected first sample leaves unsynced");
	zassert_equal(ts.offset_to_parent, 0, "estimate untouched");

	/* A good sample afterwards still seeds normally. */
	struct remappr_sync_sample ok = {.offset_us = 10, .delay_us = 4};

	zassert_true(remappr_timesync_update(&ts, &ok, 0));
	zassert_equal(ts.offset_to_parent, 10);
}

ZTEST(timesync, test_delay_gate_rejects_burst_skewed_sample)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	/* Establish a low delay floor. */
	struct remappr_sync_sample base = {.offset_us = 100, .delay_us = 40};

	zassert_true(remappr_timesync_update(&ts, &base, 0));
	zassert_equal(ts.best_delay, 40);

	/* A RESP queued behind a burst: delay far above the floor carries a wildly
	 * wrong offset. It must be rejected and must not move the estimate. */
	struct remappr_sync_sample skew = {.offset_us = -9000, .delay_us = 5000};

	zassert_false(remappr_timesync_update(&ts, &skew, 0), "skewed sample gated");
	zassert_equal(ts.offset_to_parent, 100, "offset unchanged by rejected sample");
	zassert_equal(ts.best_delay, 40, "floor unchanged");
	zassert_equal(ts.delay_to_parent, 40, "delay-to-parent reflects last accepted");

	/* A sample within tolerance (normal jitter, ceiling = 40 + 20 + slack) is
	 * still accepted. */
	struct remappr_sync_sample jit = {.offset_us = 100, .delay_us = 60};

	zassert_true(remappr_timesync_update(&ts, &jit, 0), "in-tolerance jitter kept");
}

/* On HW (U5A5 + U575 over USART) the floor came from the first samples at join;
 * the steady delay then sat above its ceiling for good, every resync was gated
 * and the offset froze while the clocks drifted 434 ppm apart: 36 min later a
 * follower's mode-A stamps were 950 ms off and every tap resolved as a hold. */
ZTEST(timesync, test_delay_gate_refloors_after_persistent_rise)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	struct remappr_sync_sample base = {.offset_us = 100, .delay_us = 40};

	zassert_true(remappr_timesync_update(&ts, &base, 0));

	/* The link's delay rises for good (and the clocks keep drifting). */
	struct remappr_sync_sample risen = {.offset_us = 500, .delay_us = 900};

	for (int i = 1; i < REMAPPR_TIMESYNC_REFLOOR_RUN; i++) {
		zassert_false(remappr_timesync_update(&ts, &risen, 0),
			      "gated sample %d", i);
	}
	zassert_equal(ts.offset_to_parent, 100, "run so far leaves the estimate");
	zassert_equal(ts.best_delay, 40);

	zassert_true(remappr_timesync_update(&ts, &risen, 0),
		     "the run's last sample re-learns the floor and is taken");
	zassert_equal(ts.best_delay, 900, "floor re-learned from the run");
	zassert_equal(ts.offset_to_parent, 200, "estimate tracks again (EMA)");
	zassert_true(remappr_timesync_update(&ts, &risen, 0), "and keeps tracking");
}

ZTEST(timesync, test_delay_gate_accepted_sample_restarts_run)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	struct remappr_sync_sample base = {.offset_us = 100, .delay_us = 40};
	struct remappr_sync_sample skew = {.offset_us = -9000, .delay_us = 5000};

	zassert_true(remappr_timesync_update(&ts, &base, 0));
	for (int i = 1; i < REMAPPR_TIMESYNC_REFLOOR_RUN; i++) {
		zassert_false(remappr_timesync_update(&ts, &skew, 0));
	}
	/* One good sample: the skewed ones were bursts, not a new floor. */
	zassert_true(remappr_timesync_update(&ts, &base, 0));
	for (int i = 1; i < REMAPPR_TIMESYNC_REFLOOR_RUN; i++) {
		zassert_false(remappr_timesync_update(&ts, &skew, 0),
			      "run restarted, sample %d still gated", i);
	}
	zassert_equal(ts.best_delay, 40, "floor kept");
	zassert_equal(ts.offset_to_parent, 100, "estimate untouched by bursts");
}

ZTEST(timesync, test_delay_gate_refloor_takes_run_minimum)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	struct remappr_sync_sample base = {.offset_us = 100, .delay_us = 40};

	zassert_true(remappr_timesync_update(&ts, &base, 0));
	for (int i = 1; i < REMAPPR_TIMESYNC_REFLOOR_RUN; i++) {
		struct remappr_sync_sample s = {.offset_us = 500,
						.delay_us = (i == 3) ? 700 : 900};

		zassert_false(remappr_timesync_update(&ts, &s, 0));
	}
	/* The run ends on an outlier: the floor drops to the run's best (700,
	 * ceiling 1300) and the outlier itself is still refused. */
	struct remappr_sync_sample spike = {.offset_us = -9000, .delay_us = 2000};

	zassert_false(remappr_timesync_update(&ts, &spike, 0), "outlier gated");
	zassert_equal(ts.best_delay, 700, "floor = run minimum");
	zassert_equal(ts.offset_to_parent, 100, "estimate untouched");

	struct remappr_sync_sample ok = {.offset_us = 500, .delay_us = 800};

	zassert_true(remappr_timesync_update(&ts, &ok, 0), "next normal sample taken");
}

/* Wire-extreme inputs must not hit signed overflow: a first sample whose delay is
 * near INT32_MAX seeds the floor, and the 1.5x ceiling for the next sample is then
 * computed without wrapping (a wrapped ceiling would gate every later sample, or
 * admit an absurd one). Offsets at opposite int32 extremes fold without wrapping. */
ZTEST(timesync, test_extreme_wire_values_do_not_overflow)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	struct remappr_sync_sample huge = {.offset_us = INT32_MAX, .delay_us = INT32_MAX - 1};

	zassert_true(remappr_timesync_update(&ts, &huge, 0), "first sample taken");
	zassert_equal(ts.best_delay, INT32_MAX - 1);

	/* Any non-negative delay is under 1.5x of that floor: still accepted. */
	struct remappr_sync_sample next = {.offset_us = INT32_MIN, .delay_us = 10};

	zassert_true(remappr_timesync_update(&ts, &next, 0), "ceiling did not wrap");
	/* Offsets are mod 2^32 like the clocks: INT32_MIN is 1 us past INT32_MAX,
	 * so the residual is +1 (a quarter of it rounds to 0), not a 4e9 us swing. */
	zassert_equal(ts.offset_to_parent, INT32_MAX, "wrap-adjacent sample is 1 us on (%d)",
		      ts.offset_to_parent);

	/* Root chaining is mod 2^32, like the clock domain itself. */
	struct remappr_sync_sample s = {.offset_us = 10, .delay_us = 10};

	remappr_timesync_init(&ts);
	zassert_true(remappr_timesync_update(&ts, &s, INT32_MAX));
	zassert_equal((uint32_t)ts.root_offset, (uint32_t)INT32_MAX + 10U,
		      "root offset wraps like the u32 clock");
}

/* ---- rate tracking -------------------------------------------------------- */

ZTEST(timesync, test_compute_sets_exchange_midpoint)
{
	struct remappr_sync_sample s;

	zassert_equal(remappr_timesync_compute(1000, 5000, 5100, 3000, &s), REMAPPR_NP_OK);
	zassert_equal(s.at_us, 2000u, "midpoint of t1..t4");
	zassert_equal(remappr_timesync_compute(0xFFFFFF00u, 0, 0, 0x100u, &s), REMAPPR_NP_OK);
	zassert_equal(s.at_us, 0u, "midpoint across the u32 wrap");
}

/* The true offset of a child whose clock runs @p ppm slow, at child time @p t. */
static int32_t drifting_offset(int32_t base, int32_t ppm, uint32_t t0, uint32_t t)
{
	return base + (int32_t)(((int64_t)(int32_t)(t - t0) * ppm) / 1000000);
}

/* HW 2026-11-21: two bench STM32s drift ~400 ppm apart. An offset-only EMA
 * trailed that ramp by 3 resyncs (~1.2 ms) plus up to a resync's drift, so a
 * follower's stamps read 1.4–1.7 ms old for a ~0.2 ms link. */
ZTEST(timesync, test_rate_tracks_drift_between_samples)
{
	struct remappr_timesync ts;
	const uint32_t t0 = 0xFFF00000u; /* the samples straddle the u32 wrap */

	remappr_timesync_init(&ts);
	for (uint32_t i = 0; i < 4; i++) {
		uint32_t at = t0 + i * 1000000u;
		struct remappr_sync_sample s = {
			.offset_us = drifting_offset(-4270000, 400, t0, at),
			.delay_us = 300,
			.at_us = at,
		};

		zassert_true(remappr_timesync_update(&ts, &s, 0));
	}
	zassert_within(ts.rate_ppb, 400000, 1000, "rate learned (%d ppb)", ts.rate_ppb);

	/* Half a resync after the last sample, the estimate is still on the ramp. */
	uint32_t now = t0 + 3500000u;
	uint32_t want = now + (uint32_t)drifting_offset(-4270000, 400, t0, now);

	zassert_within((int32_t)(remappr_timesync_to_root(&ts, now) - want), 0, 3,
		       "extrapolated to now");
}

ZTEST(timesync, test_rate_ignores_samples_too_close_together)
{
	struct remappr_timesync ts;
	struct remappr_sync_sample a = {.offset_us = 0, .delay_us = 10, .at_us = 1000000};
	struct remappr_sync_sample b = {.offset_us = 40, .delay_us = 10, .at_us = 1010000};

	remappr_timesync_init(&ts);
	zassert_true(remappr_timesync_update(&ts, &a, 0));
	zassert_true(remappr_timesync_update(&ts, &b, 0));
	zassert_equal(ts.rate_ppb, 0, "10 ms apart: jitter, not rate");
	zassert_equal(ts.offset_to_parent, 10, "still a plain EMA step");
}

ZTEST(timesync, test_rate_is_clamped_and_extrapolation_bounded)
{
	struct remappr_timesync ts;
	struct remappr_sync_sample a = {.offset_us = 0, .delay_us = 10, .at_us = 0};
	struct remappr_sync_sample b = {.offset_us = 1000000, .delay_us = 10, .at_us = 200000};

	remappr_timesync_init(&ts);
	zassert_true(remappr_timesync_update(&ts, &a, 0));
	zassert_true(remappr_timesync_update(&ts, &b, 0));
	zassert_equal(ts.rate_ppb, REMAPPR_TIMESYNC_RATE_MAX_PPB, "absurd slope clamped");

	/* 20 min without a sample (inside the u32 µs half-range) extrapolates no
	 * further than MAX_DT. */
	int64_t cap = ((int64_t)REMAPPR_TIMESYNC_RATE_MAX_PPB *
		       REMAPPR_TIMESYNC_RATE_MAX_DT_US) / 1000000000;
	uint32_t later = b.at_us + 1200000000u;

	zassert_equal(remappr_timesync_to_root(&ts, later) - later,
		      (uint32_t)ts.root_offset + (uint32_t)cap);
}

/* A relay's own drift to the root changes the offset it advertises each resync;
 * filtered toward the root, the child's rate holds both hops. */
ZTEST(timesync, test_rate_includes_the_parents_drift_to_root)
{
	struct remappr_timesync ts;

	remappr_timesync_init(&ts);
	for (uint32_t i = 0; i < 4; i++) {
		uint32_t at = i * 1000000u;
		struct remappr_sync_sample s = {
			.offset_us = drifting_offset(100, 100, 0, at),
			.delay_us = 300,
			.at_us = at,
		};

		zassert_true(remappr_timesync_update(&ts, &s, drifting_offset(2000, 300, 0, at)));
	}
	zassert_within(ts.rate_ppb, 400000, 1000, "child + parent drift (%d ppb)", ts.rate_ppb);
	zassert_within(ts.offset_to_parent, drifting_offset(100, 100, 0, 3000000), 2);
}

ZTEST_SUITE(timesync, NULL, NULL, NULL, NULL, NULL);
