/*
 * Time-sync (§23) tests: PTP offset/delay computation (incl. clock wrap),
 * SYNC_REQ/SYNC_RESP serde with golden vectors, the EMA filter, best-delay
 * tracking, and hop-by-hop root-offset chaining.
 *
 * SPDX-License-Identifier: Apache-2.0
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

ZTEST_SUITE(timesync, NULL, NULL, NULL, NULL, NULL);
