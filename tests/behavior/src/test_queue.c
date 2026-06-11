/*
 * Event-queue policy suite (§24): drop-newest for presses, never-drop-release
 * (a release evicts the newest queued press to make room), and force-resolve
 * of a pending decision on overflow so nothing strands. Drops are counted.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[2];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP,
		.flavor = REMAPPR_TH_HOLD_PREFERRED,
		.tap = U_A,
		.hold = REMAPPR_MOD_LSHIFT,
		.tapping_term_ms = 200,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

static int post(uint16_t pos, bool pressed, uint32_t t)
{
	struct remappr_key_event ev = {.position = pos, .pressed = pressed,
				       .time_us = t};
	return remappr_engine_post(&g_eng, &ev);
}

ZTEST(queue, test_drop_newest_press_on_overflow)
{
	build();
	/* Fill the queue with presses (positions wrap but queue is by-count). */
	for (int i = 0; i < REMAPPR_BEHAVIOR_EVENT_QUEUE; i++) {
		zassert_equal(post(1, true, MS(i)), 0, "fill should succeed");
	}
	/* One more press is dropped (newest). */
	zassert_equal(post(1, true, MS(999)), -1, "overflow press dropped");
	zassert_equal(remappr_engine_get_stats(&g_eng).dropped_presses, 1,
		      "press drop counted");
}

ZTEST(queue, test_release_evicts_newest_press)
{
	build();
	for (int i = 0; i < REMAPPR_BEHAVIOR_EVENT_QUEUE; i++) {
		(void)post(1, true, MS(i));
	}
	/* An incoming release must NOT be dropped: it evicts a queued press. */
	zassert_equal(post(0, false, MS(999)), -1, "policy applied");
	struct remappr_engine_stats s = remappr_engine_get_stats(&g_eng);

	zassert_equal(s.dropped_presses, 1, "a press was evicted, not the release");
	zassert_equal(s.dropped_releases, 0, "no release lost");
	zassert_equal(g_eng.inq_count, REMAPPR_BEHAVIOR_EVENT_QUEUE,
		      "queue stayed full with the release admitted");
}

ZTEST(queue, test_overflow_force_resolves_pending)
{
	build();
	/* Start a tap-hold decision pending. */
	press(0, MS(0));
	zassert_true(g_eng.pending.active, "decision pending");

	/* Overflow the queue without pumping. */
	for (int i = 0; i < REMAPPR_BEHAVIOR_EVENT_QUEUE; i++) {
		(void)post(1, true, MS(100 + i));
	}
	(void)post(1, true, MS(9999)); /* triggers force-resolve */

	zassert_false(g_eng.pending.active, "pending force-resolved");
	zassert_true(remappr_engine_get_stats(&g_eng).forced_resolves >= 1,
		     "force-resolve counted");
	zassert_true(cap_key_ever(U_A), "fail-open-as-tap emitted A");
}

ZTEST_SUITE(queue, NULL, NULL, NULL, NULL, NULL);
