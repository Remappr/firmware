/*
 * The report queue behind the mouse and gamepad HID submits
 * (subsys/remappr/hid/include/remappr/hid_report_queue.h): one report in flight, a few waiting,
 * the newest waiting one taking later reports in, sent in order as the host
 * reads each, and -EAGAIN (never a block) when full or the host stalls.
 *
 * The test report is [key, sum]: reports with the same key merge by adding
 * their sums, as mouse motion does under the same buttons.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases for one header-only queue

#include <zephyr/ztest.h>

#include <remappr/hid_report_queue.h>

#define LEN   2U
#define DEPTH 3U
#define STALL 20U

static bool sum_merge(uint8_t *into, const uint8_t *next)
{
	if (into[0] != next[0]) {
		return false;
	}
	into[1] = (uint8_t)(into[1] + next[1]);
	return true;
}

static uint8_t tx[LEN];
REMAPPR_HID_RQ_DEFINE(q, tx, LEN, DEPTH, sum_merge);

static int offer(uint8_t key, uint8_t sum, int64_t now)
{
	const uint8_t r[LEN] = {key, sum};

	return remappr_hid_rq_offer(&q, r, now, STALL);
}

/* The host read tx: the next one must be [key, sum]. */
static void expect_next(uint8_t key, uint8_t sum)
{
	zassert_true(remappr_hid_rq_done(&q, 0));
	zassert_equal(tx[0], key);
	zassert_equal(tx[1], sum);
}

ZTEST(hid_report_queue, test_idle_sends_at_once)
{
	zassert_equal(offer(1, 5, 0), REMAPPR_HID_RQ_SEND);
	zassert_equal(tx[0], 1);
	zassert_equal(tx[1], 5);
	zassert_false(remappr_hid_rq_done(&q, 0), "nothing waits");
	zassert_equal(offer(2, 1, 0), REMAPPR_HID_RQ_SEND, "idle again");
}

ZTEST(hid_report_queue, test_waiting_reports_go_in_order)
{
	zassert_equal(offer(1, 1, 0), REMAPPR_HID_RQ_SEND);
	zassert_ok(offer(2, 1, 0));
	zassert_ok(offer(3, 1, 0));
	expect_next(2, 1);
	expect_next(3, 1);
	zassert_false(remappr_hid_rq_done(&q, 0));
}

ZTEST(hid_report_queue, test_newest_waiting_report_takes_merges)
{
	zassert_equal(offer(1, 1, 0), REMAPPR_HID_RQ_SEND);
	/* Same key as the one in flight: it is the host's already, so it waits. */
	zassert_ok(offer(1, 2, 0));
	zassert_ok(offer(1, 3, 0));
	zassert_equal(tx[1], 1, "the report in flight is never touched");
	zassert_ok(offer(2, 4, 0));
	zassert_ok(offer(2, 5, 0));
	/* Only into the newest: a key 1 after key 2 waits on its own. */
	zassert_ok(offer(1, 6, 0));
	expect_next(1, 5);
	expect_next(2, 9);
	expect_next(1, 6);
	zassert_false(remappr_hid_rq_done(&q, 0));
}

ZTEST(hid_report_queue, test_full_queue_says_again)
{
	zassert_equal(offer(1, 1, 0), REMAPPR_HID_RQ_SEND);
	for (uint8_t i = 0U; i < DEPTH; i++) {
		zassert_ok(offer(2U + i, 1, 0));
	}
	zassert_equal(offer(9, 1, 0), -EAGAIN);
	/* A report that merges still fits. */
	zassert_ok(offer(1U + DEPTH, 1, 0));
	expect_next(2, 1);
	zassert_ok(offer(9, 1, 0), "a slot is free again");
	expect_next(3, 1);
	expect_next(1U + DEPTH, 2);
	expect_next(9, 1);
	zassert_false(remappr_hid_rq_done(&q, 0));
}

ZTEST(hid_report_queue, test_stalled_host_says_again)
{
	zassert_equal(offer(1, 1, 100), REMAPPR_HID_RQ_SEND);
	zassert_ok(offer(2, 1, 100 + STALL));
	zassert_equal(offer(3, 1, 101 + STALL), -EAGAIN, "unread past the stall time");
	/* Read at last: the clock starts again with the next report. */
	zassert_true(remappr_hid_rq_done(&q, 200));
	zassert_ok(offer(3, 1, 200 + STALL));
	expect_next(3, 1);
	zassert_false(remappr_hid_rq_done(&q, 0));
}

ZTEST(hid_report_queue, test_reset_drops_everything)
{
	zassert_equal(offer(1, 1, 0), REMAPPR_HID_RQ_SEND);
	zassert_ok(offer(2, 1, 0));
	remappr_hid_rq_reset(&q);
	/* A completion that comes after the reset sends nothing. */
	zassert_false(remappr_hid_rq_done(&q, 0));
	zassert_equal(offer(3, 1, 0), REMAPPR_HID_RQ_SEND);
}

ZTEST(hid_report_queue, test_ring_wraps)
{
	zassert_equal(offer(0, 0, 0), REMAPPR_HID_RQ_SEND);
	for (uint8_t i = 1U; i < 4U * DEPTH; i++) {
		zassert_ok(offer(i, i, 0));
		expect_next(i, i);
	}
	zassert_false(remappr_hid_rq_done(&q, 0));
}

static void before_each(void *fixture)
{
	ARG_UNUSED(fixture);
	remappr_hid_rq_reset(&q);
}

ZTEST_SUITE(hid_report_queue, NULL, NULL, before_each, NULL, NULL);
