/*
 * Pointer accumulator (§15/§29, M9): delta summation + saturation, button
 * latching, dirty/pending tracking, and snapshot coalescing into the
 * remappr_radio_mouse report (button retention, delta consumption).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/mouse.h>

#include <stdint.h>

ZTEST_SUITE(mouse_acc, NULL, NULL, NULL, NULL, NULL);

/* A fresh accumulator has nothing to send and snapshots to nothing. */
ZTEST(mouse_acc, test_reset_idle)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	zassert_false(remappr_mouse_pending(&acc));
	zassert_false(remappr_mouse_snapshot(&acc, &out));
}

/* Motion sums across events and snapshots once, then clears. */
ZTEST(mouse_acc, test_move_accumulates)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_move(&acc, 3, -4);
	remappr_mouse_move(&acc, 10, 1);
	zassert_true(remappr_mouse_pending(&acc));

	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.dx, 13);
	zassert_equal(out.dy, -3);
	zassert_equal(out.buttons, 0);
	zassert_equal(out.wheel, 0);
	zassert_equal(out.hwheel, 0);

	/* Deltas are consumed; nothing left to send. */
	zassert_false(remappr_mouse_pending(&acc));
	zassert_false(remappr_mouse_snapshot(&acc, &out));
}

/* A zero-magnitude move never marks the accumulator dirty. */
ZTEST(mouse_acc, test_zero_move_not_dirty)
{
	struct remappr_mouse_acc acc;

	remappr_mouse_reset(&acc);
	remappr_mouse_move(&acc, 0, 0);
	zassert_false(remappr_mouse_pending(&acc));
}

/* Motion saturates to the int16 wire range, wheel to int8. */
ZTEST(mouse_acc, test_saturation)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_move(&acc, 40000, -40000);
	remappr_mouse_wheel(&acc, 500, -500);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.dx, INT16_MAX);
	zassert_equal(out.dy, INT16_MIN);
	zassert_equal(out.wheel, INT8_MAX);
	zassert_equal(out.hwheel, INT8_MIN);
}

/* Regression: deltas piling up with no snapshot (a stalled link) must clamp at
 * the i32 rails instead of overflowing (undefined behavior, sign flip). */
ZTEST(mouse_acc, test_accumulator_saturates_at_i32_rails)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_move(&acc, INT32_MAX, INT32_MIN);
	remappr_mouse_move(&acc, 1000, -1000);
	remappr_mouse_wheel(&acc, INT32_MAX, INT32_MIN);
	remappr_mouse_wheel(&acc, 1, -1);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.dx, INT16_MAX, "no wrap to negative");
	zassert_equal(out.dy, INT16_MIN, "no wrap to positive");
	zassert_equal(out.wheel, INT8_MAX);
	zassert_equal(out.hwheel, INT8_MIN);
}

/* Wheel and horizontal wheel land in their own fields. */
ZTEST(mouse_acc, test_wheel)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_wheel(&acc, 2, 0);
	remappr_mouse_wheel(&acc, 0, -1);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.wheel, 2);
	zassert_equal(out.hwheel, -1);
}

/* Buttons latch as a bitmap (bit N = button N+1) and survive a snapshot. */
ZTEST(mouse_acc, test_button_latch)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_button(&acc, 0, true);  /* button 1 */
	remappr_mouse_button(&acc, 2, true);  /* button 3 */
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.buttons, (uint8_t)(BIT(0) | BIT(2)));

	/* Held buttons keep reporting after deltas drain: a later move still
	 * carries the latched bitmap. */
	remappr_mouse_move(&acc, 1, 0);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.buttons, (uint8_t)(BIT(0) | BIT(2)));
	zassert_equal(out.dx, 1);

	/* Release one — the other stays down. */
	remappr_mouse_button(&acc, 0, false);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.buttons, (uint8_t)BIT(2));
}

/* A button edge with no motion still produces exactly one report. */
ZTEST(mouse_acc, test_button_only_report)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_button(&acc, 1, true);
	zassert_true(remappr_mouse_pending(&acc));
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.buttons, (uint8_t)BIT(1));
	zassert_equal(out.dx, 0);
	zassert_equal(out.dy, 0);

	/* No change -> no new report. */
	zassert_false(remappr_mouse_snapshot(&acc, &out));
}

/* Re-asserting an already-set button is not a change. */
ZTEST(mouse_acc, test_button_idempotent)
{
	struct remappr_mouse_acc acc;

	remappr_mouse_reset(&acc);
	remappr_mouse_button(&acc, 0, true);
	(void)remappr_mouse_snapshot(&acc, &(struct remappr_radio_mouse){0});
	zassert_false(remappr_mouse_pending(&acc));

	remappr_mouse_button(&acc, 0, true); /* already down */
	zassert_false(remappr_mouse_pending(&acc));
}

/* Out-of-range button indices are ignored. */
ZTEST(mouse_acc, test_button_out_of_range)
{
	struct remappr_mouse_acc acc;

	remappr_mouse_reset(&acc);
	remappr_mouse_button(&acc, REMAPPR_MOUSE_BUTTON_MAX + 1, true);
	zassert_false(remappr_mouse_pending(&acc));
	zassert_equal(acc.buttons, 0);
}

/* set_buttons replaces the whole bitmap and tracks change. */
ZTEST(mouse_acc, test_set_buttons)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_set_buttons(&acc, 0xFF);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.buttons, 0xFF);

	remappr_mouse_set_buttons(&acc, 0xFF); /* no change */
	zassert_false(remappr_mouse_pending(&acc));

	remappr_mouse_set_buttons(&acc, 0x00);
	zassert_true(remappr_mouse_pending(&acc));
}

/* NULL arguments are tolerated (no crash, no report). */
ZTEST(mouse_acc, test_null_safety)
{
	struct remappr_radio_mouse out;

	remappr_mouse_reset(NULL);
	remappr_mouse_move(NULL, 1, 1);
	remappr_mouse_wheel(NULL, 1, 1);
	remappr_mouse_button(NULL, 0, true);
	remappr_mouse_set_buttons(NULL, 1);
	zassert_false(remappr_mouse_pending(NULL));
	zassert_false(remappr_mouse_snapshot(NULL, &out));
}

/* Audit 2026-11 #66: motion past the report range is carried to the next
 * report, not cut off. */
ZTEST(mouse_acc, test_excess_motion_carried)
{
	struct remappr_mouse_acc acc;
	struct remappr_radio_mouse out;

	remappr_mouse_reset(&acc);
	remappr_mouse_move(&acc, 40000, -40000);
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.dx, INT16_MAX);
	zassert_equal(out.dy, INT16_MIN);
	zassert_true(remappr_mouse_pending(&acc), "the rest is still owed");
	zassert_true(remappr_mouse_snapshot(&acc, &out));
	zassert_equal(out.dx, 40000 - INT16_MAX);
	zassert_equal(out.dy, -40000 - INT16_MIN);
	zassert_false(remappr_mouse_pending(&acc));
}
