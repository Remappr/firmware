/*
 * Dongle per-interface HID report queue (lib/dongle_hub/include/remappr/dongle_report_fifo.h):
 * a tap inside one host poll gap must survive, mouse motion must merge, and a
 * full queue must collapse into its newest entry only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/dongle_report_fifo.h>

#include <string.h>

static struct remappr_rfifo q;

static void reset(void *f)
{
	ARG_UNUSED(f);
	memset(&q, 0, sizeof(q));
}

ZTEST_SUITE(report_fifo, NULL, NULL, reset, NULL, NULL);

static void push_key(uint8_t usage)
{
	uint8_t r[REMAPPR_KBD_BOOT_LEN] = { 0 };

	r[2] = usage;
	zassert_ok(remappr_rfifo_push(&q, r, sizeof(r)));
}

static uint8_t pop_key(void)
{
	const struct remappr_rfifo_entry *e = remappr_rfifo_peek(&q);

	zassert_not_null(e);
	zassert_equal(e->len, REMAPPR_KBD_BOOT_LEN);
	uint8_t usage = e->data[2];

	remappr_rfifo_pop(&q);
	return usage;
}

/* The bug this replaces: press + release while the buffer is busy left only
 * the release, so the host never saw the tap. */
ZTEST(report_fifo, test_tap_in_one_poll_gap_survives)
{
	push_key(0x04);
	push_key(0x00);

	zassert_equal(pop_key(), 0x04, "press first");
	zassert_equal(pop_key(), 0x00, "then release");
	zassert_true(remappr_rfifo_empty(&q));
	zassert_equal(q.collapsed, 0U);
}

ZTEST(report_fifo, test_repeat_of_newest_is_dropped)
{
	push_key(0x04);
	push_key(0x04); /* keepalive replay of the same state */

	zassert_equal(q.count, 1U);
	zassert_equal(q.collapsed, 0U);
}

ZTEST(report_fifo, test_full_queue_collapses_into_newest)
{
	for (uint8_t i = 0; i < REMAPPR_RFIFO_DEPTH; i++) {
		push_key(0x04 + i);
	}
	push_key(0x30);

	zassert_equal(q.count, REMAPPR_RFIFO_DEPTH);
	zassert_equal(q.collapsed, 1U);
	for (uint8_t i = 0; i + 1U < REMAPPR_RFIFO_DEPTH; i++) {
		zassert_equal(pop_key(), 0x04 + i, "oldest transitions kept in order");
	}
	zassert_equal(pop_key(), 0x30, "newest state wins the last slot");
}

ZTEST(report_fifo, test_wraps_around)
{
	for (int round = 0; round < 3 * REMAPPR_RFIFO_DEPTH; round++) {
		push_key((uint8_t)(0x04 + (round % 20)));
		zassert_equal(pop_key(), (uint8_t)(0x04 + (round % 20)));
	}
	zassert_true(remappr_rfifo_empty(&q));
	zassert_is_null(remappr_rfifo_peek(&q));
	remappr_rfifo_pop(&q); /* no-op when empty */
	zassert_true(remappr_rfifo_empty(&q));
}

ZTEST(report_fifo, test_bad_length_rejected)
{
	uint8_t r[REMAPPR_RFIFO_DATA_MAX + 1] = { 0 };

	zassert_equal(remappr_rfifo_push(&q, r, 0), -EINVAL);
	zassert_equal(remappr_rfifo_push(&q, r, sizeof(r)), -EINVAL);
	zassert_true(remappr_rfifo_empty(&q));
}

static struct remappr_radio_mouse pop_mouse(void)
{
	const struct remappr_rfifo_entry *e = remappr_rfifo_peek(&q);
	struct remappr_radio_mouse m;

	zassert_not_null(e);
	zassert_equal(e->len, REMAPPR_RADIO_MOUSE_PAYLOAD);
	zassert_equal(remappr_radio_mouse_decode(e->data, &m), REMAPPR_RP_OK);
	remappr_rfifo_pop(&q);
	return m;
}

ZTEST(report_fifo, test_mouse_motion_merges)
{
	struct remappr_radio_mouse a = { .dx = 10, .dy = -3, .wheel = 1 };
	struct remappr_radio_mouse b = { .dx = 5, .dy = -2, .wheel = 1 };

	zassert_ok(remappr_rfifo_push_mouse(&q, &a));
	zassert_ok(remappr_rfifo_push_mouse(&q, &b));
	zassert_equal(q.count, 1U);

	struct remappr_radio_mouse m = pop_mouse();

	zassert_equal(m.dx, 15);
	zassert_equal(m.dy, -5);
	zassert_equal(m.wheel, 2);
}

ZTEST(report_fifo, test_mouse_motion_saturates)
{
	struct remappr_radio_mouse a = { .dx = INT16_MAX - 1, .wheel = INT8_MIN };

	zassert_ok(remappr_rfifo_push_mouse(&q, &a));
	zassert_ok(remappr_rfifo_push_mouse(&q, &a));

	struct remappr_radio_mouse m = pop_mouse();

	zassert_equal(m.dx, INT16_MAX);
	zassert_equal(m.wheel, INT8_MIN);
}

ZTEST(report_fifo, test_mouse_click_in_one_poll_gap_survives)
{
	struct remappr_radio_mouse down = { .buttons = 0x01, .dx = 2 };
	struct remappr_radio_mouse up = { .buttons = 0x00, .dx = 1 };

	zassert_ok(remappr_rfifo_push_mouse(&q, &down));
	zassert_ok(remappr_rfifo_push_mouse(&q, &up));
	zassert_equal(q.count, 2U);

	struct remappr_radio_mouse m = pop_mouse();

	zassert_equal(m.buttons, 0x01);
	zassert_equal(m.dx, 2);
	m = pop_mouse();
	zassert_equal(m.buttons, 0x00);
	zassert_equal(m.dx, 1, "motion is not counted twice");
}

ZTEST(report_fifo, test_mouse_full_queue_folds_motion)
{
	struct remappr_radio_mouse m = { .dx = 1 };

	for (uint8_t i = 0; i < REMAPPR_RFIFO_DEPTH; i++) {
		m.buttons = i & 1U;
		zassert_ok(remappr_rfifo_push_mouse(&q, &m));
	}
	m.buttons = (REMAPPR_RFIFO_DEPTH & 1U);
	zassert_ok(remappr_rfifo_push_mouse(&q, &m));
	zassert_equal(q.count, REMAPPR_RFIFO_DEPTH);
	zassert_equal(q.collapsed, 1U);

	int32_t total = 0;

	while (!remappr_rfifo_empty(&q)) {
		total += pop_mouse().dx;
	}
	zassert_equal(total, REMAPPR_RFIFO_DEPTH + 1, "no motion lost in a collapse");
}
