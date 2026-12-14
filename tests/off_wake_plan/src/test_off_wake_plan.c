/*
 * The power-off wake plan (remappr/off_wake.h) on both kinds of chip: any-pin
 * wake (every pin wakes, no lines) and dedicated wake lines (only mapped pins,
 * one pin per line, the board's pick first), with a matrix that needs its
 * drive lines held, strict and partial boards.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the pure plan, no abstraction

#include <zephyr/ztest.h>

#include <remappr/off_wake.h>

#define ANY(k)     {.kind = REMAPPR_OFF_PIN_ANY, .pin_key = (k)}
#define LINE(l, k) {.kind = REMAPPR_OFF_PIN_LINE, .line = (l), .pin_key = (k)}
#define NONE(k)    {.kind = REMAPPR_OFF_PIN_CANNOT, .pin_key = (k)}

static const struct remappr_off_policy strict_hold = {.can_hold = true};
static const struct remappr_off_policy strict_nohold = {.can_hold = false};
static const struct remappr_off_policy partial_nohold = {.partial = true};

ZTEST(off_wake_plan, test_any_pin_chip_wakes_buttons_sensor_and_matrix)
{
	/* nRF-like: two buttons, a sensor IRQ, a matrix with three sense lines. */
	const struct remappr_off_pin pins[] = {ANY(1), ANY(2), ANY(3), ANY(4), ANY(5), ANY(6)};
	const struct remappr_off_input in[] = {
		{.first = 0, .count = 1}, {.first = 1, .count = 1}, {.first = 2, .count = 1},
		{.first = 3, .count = 3, .needs_hold = true},
	};
	bool ok[4];

	zassert_true(remappr_off_wake_plan(in, 4, pins, 6, &strict_hold, ok));
	zassert_true(ok[0] && ok[1] && ok[2] && ok[3]);
}

ZTEST(off_wake_plan, test_matrix_needs_held_outputs)
{
	const struct remappr_off_pin pins[] = {ANY(1), ANY(2)};
	const struct remappr_off_input in[] = {
		{.first = 0, .count = 1}, {.first = 1, .count = 1, .needs_hold = true},
	};
	bool ok[2];

	zassert_false(remappr_off_wake_plan(in, 2, pins, 2, &strict_nohold, ok),
		      "strict: the matrix would be dead");
	zassert_true(ok[0]);
	zassert_false(ok[1]);
}

ZTEST(off_wake_plan, test_dedicated_lines_strict_and_partial)
{
	/* STM32-like rig: B1 on line 2, a column on line 4, another column on
	 * no line, PSH on line 4 too (taken by the column first). */
	const struct remappr_off_pin pins[] = {LINE(2, 10), LINE(4, 11), NONE(12), LINE(4, 13)};
	const struct remappr_off_input in[] = {
		{.first = 0, .count = 1},
		{.first = 1, .count = 2, .needs_hold = true}, /* the matrix: two sense pins */
		{.first = 3, .count = 1},
	};
	bool ok[3];

	zassert_false(remappr_off_wake_plan(in, 3, pins, 4, &strict_nohold, ok));
	zassert_true(remappr_off_wake_plan(in, 3, pins, 4, &partial_nohold, ok));
	zassert_true(ok[0], "B1");
	zassert_false(ok[1], "the matrix cannot hold its drive lines nor wake every column");
	zassert_true(ok[2], "PSH gets line 4: the matrix that failed took no line");
}

ZTEST(off_wake_plan, test_line_clash_first_or_board_pick)
{
	const struct remappr_off_pin first[] = {LINE(4, 1), LINE(4, 2)};
	struct remappr_off_pin picked[] = {LINE(4, 1), LINE(4, 2)};
	const struct remappr_off_input in[] = {{.first = 0, .count = 1}, {.first = 1, .count = 1}};
	bool ok[2];

	(void)remappr_off_wake_plan(in, 2, first, 2, &partial_nohold, ok);
	zassert_true(ok[0]);
	zassert_false(ok[1], "first in order takes the line");

	picked[1].preferred = true;
	(void)remappr_off_wake_plan(in, 2, picked, 2, &partial_nohold, ok);
	zassert_false(ok[0]);
	zassert_true(ok[1], "the board's pick takes the line");
}

ZTEST(off_wake_plan, test_dead_or_empty_inputs)
{
	const struct remappr_off_pin pins[] = {ANY(1)};
	const struct remappr_off_input dead[] = {{.first = 0, .count = 1}, {.dead = true}};
	const struct remappr_off_input none[] = {{.dead = true}};
	bool ok[2];

	zassert_false(remappr_off_wake_plan(dead, 2, pins, 1, &strict_hold, ok),
		      "a dead wake input keeps a strict board out of off");
	zassert_true(remappr_off_wake_plan(dead, 2, pins, 1, &partial_nohold, ok));
	zassert_false(remappr_off_wake_plan(none, 1, pins, 1, &partial_nohold, ok),
		      "nothing wakes it: never off");
	zassert_false(remappr_off_wake_plan(NULL, 0, pins, 0, &partial_nohold, ok));
}

ZTEST(off_wake_plan, test_same_pin_twice_keeps_its_line)
{
	const struct remappr_off_pin pins[] = {LINE(3, 7), LINE(3, 7)};
	const struct remappr_off_input in[] = {{.first = 0, .count = 1}, {.first = 1, .count = 1}};
	bool ok[2];

	zassert_true(remappr_off_wake_plan(in, 2, pins, 2, &strict_nohold, ok));
}

ZTEST_SUITE(off_wake_plan, NULL, NULL, NULL, NULL, NULL);
