/*
 * Event-queue policy suite (§24): drop-newest for presses, never-drop-release
 * (a release evicts the newest queued press to make room), and force-resolve
 * of a pending decision on overflow so nothing strands. Drops are counted.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	/* Start a tap-hold decision pending. */
	press(0, MS(0));
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	zassert_true(g_eng.pending.active, "decision pending");
#endif

	/* Overflow the queue without pumping. */
	for (int i = 0; i < REMAPPR_BEHAVIOR_EVENT_QUEUE; i++) {
		(void)post(1, true, MS(100 + i));
	}
	(void)post(1, true, MS(9999)); /* triggers force-resolve */

#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	zassert_false(g_eng.pending.active, "pending force-resolved");
#endif
	zassert_true(remappr_engine_get_stats(&g_eng).forced_resolves >= 1,
		     "force-resolve counted");
	zassert_true(cap_key_ever(U_A), "fail-open-as-tap emitted A");
}

/* Audit 2026-11 #58: one drain must replay events in CAPTURE order, not arrival
 * order. Mode A posts a follower's edge with its capture time, which can be
 * earlier than a local edge already queued (the bus adds latency). Here the
 * local mod-tap is released at 30 ms, but a follower key pressed at 10 ms only
 * arrives after that release. In capture order the follower press interrupts the
 * pending hold-preferred decision, so the result is Shift+B; in arrival order
 * the mod-tap's own release resolves it as a tap first (A, then a bare B). */
ZTEST(queue, test_drain_replays_in_capture_order)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	(void)post(0, true, MS(0));   /* local mod-tap down */
	(void)post(0, false, MS(30)); /* local mod-tap up */
	(void)post(1, true, MS(10));  /* follower B down, arrives late */
	(void)post(1, false, MS(40)); /* follower B up */
	remappr_engine_pump(&g_eng, MS(50));

	bool shifted_b = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, U_B) && (cap_mods(i) & REMAPPR_MOD_LSHIFT) != 0U) {
			shifted_b = true;
		}
	}
	zassert_true(shifted_b, "B was pressed inside the hold: Shift+B");
	zassert_false(cap_key_ever(U_A), "the mod-tap resolved as a hold, not a tap");
	zassert_equal(cap_last()[0], 0U, "everything released at the end");
}

/* The same contract for plain keys: a late-arriving earlier press reaches the
 * host first. */
ZTEST(queue, test_drain_orders_plain_presses)
{
	build();
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	(void)post(1, true, MS(20)); /* B, captured second, queued first */
	(void)post(0, true, MS(10)); /* A, captured first, arrives late */
	remappr_engine_pump(&g_eng, MS(30));

	zassert_true(cap_count() >= 2U, "two reports");
	zassert_true(cap_has_key(0, U_A), "A reached the host first");
	zassert_false(cap_has_key(0, U_B), "B was not yet down in the first report");
}

/* §5.10 late slack: a tap-hold deadline waits late_us past its term, so a
 * member's release captured just before the term but arriving after it still
 * resolves the key as a tap. Without the slack the term decides a hold first. */
ZTEST(queue, test_late_slack_keeps_a_late_release_a_tap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	uint32_t due = 0U;

	build();
	remappr_engine_set_late_us(&g_eng, 2000U);
	(void)post(0, true, MS(0));
	remappr_engine_pump(&g_eng, MS(0));
	zassert_true(remappr_engine_next_deadline(&g_eng, MS(0), &due));
	zassert_equal(due, MS(200) + 2000U, "the term plus the slack");
	remappr_engine_pump(&g_eng, MS(201)); /* past the term, inside the slack */
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no hold yet");
	(void)post(0, false, MS(199)); /* captured before the term, arrives late */
	remappr_engine_pump(&g_eng, MS(202));
	zassert_true(cap_key_ever(U_A), "resolved as a tap");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "never held");

	build(); /* no slack: the term decides at 201 ms */
	(void)post(0, true, MS(0));
	remappr_engine_pump(&g_eng, MS(201));
	(void)post(0, false, MS(199));
	remappr_engine_pump(&g_eng, MS(202));
	zassert_false(cap_key_ever(U_A), "without the slack it was a hold");
	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT));
}

ZTEST_SUITE(queue, NULL, NULL, NULL, NULL, NULL);
