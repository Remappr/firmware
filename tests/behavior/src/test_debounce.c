/*
 * Debounce suite: per-key asymmetric eager-press / defer-release (§28). A
 * press reports immediately; a release is held back for the release window and
 * cancelled if the key bounces back down inside it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[1];
static struct remappr_keymap km;

static void build(uint16_t release_ms)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 1,
		.default_tapping_term_ms = 200,
		.release_debounce_ms = release_ms,
	};
	eng_start(&km);
}

ZTEST(debounce, test_press_is_eager)
{
	build(5);
	press(0, MS(0));
	zassert_true(cap_has_key(0, U_A), "press reported immediately");
}

ZTEST(debounce, test_bounce_within_window_is_filtered)
{
	build(5);
	press(0, MS(0));
	release(0, MS(1)); /* deferred to t=6 ms */
	press(0, MS(3));   /* bounce back down inside window => cancel release */
	tick(MS(10));      /* past the original deadline */

	zassert_true(cap_has_key(cap_count() - 1, U_A), "key stayed down");
}

ZTEST(debounce, test_stable_release_fires_after_window)
{
	build(5);
	press(0, MS(0));
	release(0, MS(10)); /* deferred to t=15 ms */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "not released yet");
	tick(MS(15));
	zassert_false(cap_has_key(cap_count() - 1, U_A), "released after window");
}

ZTEST(debounce, test_zero_window_is_immediate)
{
	build(0);
	press(0, MS(0));
	release(0, MS(1));
	zassert_false(cap_has_key(cap_count() - 1, U_A), "immediate release");
}

/*
 * P2: the periodic tick gates its full POSITIONS_MAX deadline scan on a count
 * of pending releases, so the count must stay exactly in step with deb[] —
 * 0 while idle (scan skipped), 1 while a release is deferred, 0 again once it
 * fires or is cancelled. A leak here would either stall the scan or never skip.
 */
ZTEST(debounce, test_release_count_idle_is_zero)
{
	build(5);
	press(0, MS(0));
	zassert_equal(g_eng.release_pending_count, 0, "no release pending");
}

ZTEST(debounce, test_release_count_tracks_deferral)
{
	build(5);
	press(0, MS(0));
	release(0, MS(10)); /* deferred to t=15 ms */
	zassert_equal(g_eng.release_pending_count, 1, "one release deferred");
	tick(MS(15));
	zassert_equal(g_eng.release_pending_count, 0, "cleared once fired");
}

ZTEST(debounce, test_release_count_bounce_cancels)
{
	build(5);
	press(0, MS(0));
	release(0, MS(1)); /* deferred */
	zassert_equal(g_eng.release_pending_count, 1, "deferred");
	press(0, MS(3));   /* bounce cancels the deferred release */
	zassert_equal(g_eng.release_pending_count, 0, "cancelled");
}

ZTEST(debounce, test_release_count_zero_window_never_defers)
{
	build(0);
	press(0, MS(0));
	release(0, MS(1));
	zassert_equal(g_eng.release_pending_count, 0, "immediate, never deferred");
}

ZTEST_SUITE(debounce, NULL, NULL, NULL, NULL, NULL);
