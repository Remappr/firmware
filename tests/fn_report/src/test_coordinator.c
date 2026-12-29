/*
 * A coordinator with two children, and what it takes from them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/function.h>
#include <remappr/node_bus.h>

#include "node_bus_internal.h"
#include "wire.h"

#define SENDS REMAPPR_NODE_CAP_FN_REPORT

static int taken;
static uint8_t taken_src;
static struct pad taken_pad;

static void on_report(uint8_t src, const struct remappr_fn_report *r)
{
	zassert_equal(r->fn, REMAPPR_FN_REPORT_GAMEPAD);
	zassert_equal(r->len, sizeof(taken_pad.b));
	taken++;
	taken_src = src;
	memcpy(taken_pad.b, r->data, sizeof(taken_pad.b));
}

static uint16_t kid_a, kid_b;

static void before(void *f)
{
	ARG_UNUSED(f);
	remappr_node_bus_set_fn_report_sink(on_report);
	kid_a = join_child(UP, SENDS, 0U);
	kid_b = join_child(DN, SENDS, 0U);
	taken = 0;
	wire_clear();
}
ZTEST_SUITE(fn_report_coordinator, NULL, wire_setup, before, NULL, NULL);

ZTEST(fn_report_coordinator, test_takes_each_members_report)
{
	const struct pad p = pad(1, 7), q = pad(2, 8);

	rx_pad(UP, kid_a, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(taken, 1);
	zassert_equal(taken_src, kid_a);
	zassert_mem_equal(taken_pad.b, p.b, sizeof(p.b));
	rx_pad(DN, kid_b, &q);
	k_sleep(K_MSEC(5));
	zassert_equal(taken, 2);
	zassert_equal(taken_src, kid_b);
	zassert_mem_equal(taken_pad.b, q.b, sizeof(q.b));
	zassert_equal(wire_times(UP, REMAPPR_PKT_FN_REPORT) + wire_times(DN, REMAPPR_PKT_FN_REPORT),
		      0, "not sent on to anyone");
}

ZTEST(fn_report_coordinator, test_refuses)
{
	const struct pad p = pad(1, 7);
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD] = {REMAPPR_FN_REPORT_GAMEPAD};
	static const uint16_t bad_src[] = {0U, 0xFEU, 0xFFU, 0x100U, 0x1FFU, 0xFFFFU};

	rx_pad(UP, kid_b, &p); /* the other port's */
	rx_pad(DN, kid_a, &p);
	k_sleep(K_MSEC(5));
	for (size_t i = 0; i < ARRAY_SIZE(bad_src); i++) {
		rx_pad(UP, bad_src[i], &p);
		rx_pad(UP, (uint16_t)(kid_a | 0x100U), &p); /* right in the low byte only */
		k_sleep(K_MSEC(5));
	}
	for (uint16_t len = 0; len <= sizeof(pl); len++) {
		if (len != REMAPPR_FN_REPORT_WIRE_MAX) {
			rx_control(UP, REMAPPR_PKT_FN_REPORT, kid_a, pl, len);
			k_sleep(K_MSEC(1));
		}
	}
	pl[1] = 1U; /* a second gamepad: nobody has one yet */
	rx_control(UP, REMAPPR_PKT_FN_REPORT, kid_a, pl, REMAPPR_FN_REPORT_WIRE_MAX);
	pl[1] = 0U;
	pl[0] = 5U; /* a function that does not exist */
	rx_control(UP, REMAPPR_PKT_FN_REPORT, kid_a, pl, REMAPPR_FN_REPORT_WIRE_MAX);
	k_sleep(K_MSEC(5));
	zassert_equal(taken, 0);

	rx_hello(UP, 0U, 0U); /* it does not say it sends them */
	rx_pad(UP, kid_a, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(taken, 0);

	leave(DN);
	rx_pad(DN, kid_b, &p); /* gone, and its id with it */
	k_sleep(K_MSEC(5));
	zassert_equal(taken, 0);
	zassert_true(remappr_node_bus_port_ready(UP), "nonsense must not cost the link");
}

/* The bit says somebody takes the reports; it follows when that changes. */
ZTEST(fn_report_coordinator, test_shows_the_bit_while_it_takes_them)
{
	const struct pad p = pad(1, 7);

	remappr_node_bus_set_fn_report_sink(NULL);
	k_sleep(K_MSEC(200));
	zassert_false(hello_caps(UP, NULL) & SENDS);
	zassert_false(hello_caps(DN, NULL) & SENDS);
	rx_pad(UP, kid_a, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(taken, 0);

	wire_clear();
	remappr_node_bus_set_fn_report_sink(on_report);
	k_sleep(K_MSEC(200));
	zassert_true(hello_caps(UP, NULL) & SENDS);
	zassert_true(hello_caps(DN, NULL) & SENDS);
}

/* A coordinator with a gamepad interface of its own (not this image) shows that
 * function too. A child that repeats both knows everything there is to know. */
ZTEST(fn_report_coordinator, test_own_gamepad_is_part_of_the_answer)
{
	struct remappr_hello hello = {.function_bits = REMAPPR_FN_KBD | REMAPPR_FN_GAMEPAD};

	nb_fnr_hello_fill(&nb_ports[UP], &hello);
	zassert_true(hello.caps & SENDS);
	zassert_equal(hello.function_bits, REMAPPR_FN_KBD | REMAPPR_FN_GAMEPAD);
	peer_knows[UP] = REMAPPR_NODE_HB_FLAG_FN_REPORT | REMAPPR_NODE_HB_FLAG_FN_GAMEPAD;
	run_ms(1000);
	zassert_equal(wire_times(UP, REMAPPR_PKT_HELLO), 0, "it greets for ever");
	peer_knows[UP] = REMAPPR_NODE_HB_FLAG_FN_REPORT;
	run_ms(300);
	zassert_true(wire_times(UP, REMAPPR_PKT_HELLO) >= 1U);
}

/* A coordinator has nobody to send its own state to. */
ZTEST(fn_report_coordinator, test_sends_none_itself)
{
	const struct pad p = pad(1, 7);

	zassert_equal(remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, p.b, sizeof(p.b)),
		      -ENODEV);
}

static void take(const struct pad *p)
{
	rx_pad(UP, kid_a, p);
	k_sleep(K_MSEC(5));
}

/* What counts as the user's doing: a button, the hat, an axis that really moved.
 * Not a repeat, and not the jitter of an axis that was left somewhere. */
ZTEST(fn_report_coordinator, test_only_a_change_is_activity)
{
	const struct pad rest = pad(0, 0), parked = pad(0, 20000), button = pad(1, 20000);
	struct pad hat = button;
	int seen;

	run_ms(1000);
	zassert_true(gone_idle());
	take(&rest);
	zassert_true(gone_idle(), "a gamepad at rest joined, nobody touched it");

	/* The first report we get of it is a repeat: those before were lost. */
	take(&parked);
	zassert_false(gone_idle(), "a state whose first report was lost must count once");
	seen = taken;
	for (int i = 0; i < 6; i++) {
		run_ms(250);
		take(&parked);
	}
	zassert_true(gone_idle(), "a repeat kept the coordinator awake");
	zassert_equal(taken, seen + 6, "the sink still gets the repeats");

	for (int i = 0; i < 40; i++) {
		const struct pad jitter = pad(0, (int16_t)(20000 + ((i & 1) ? 300 : -300)));

		run_ms(25);
		take(&jitter);
	}
	zassert_true(gone_idle(), "jitter kept the coordinator awake");

	take(&button);
	zassert_false(gone_idle(), "a button");
	run_ms(1000);
	zassert_true(gone_idle());
	hat.b[4] = 0U;
	take(&hat);
	zassert_false(gone_idle(), "the hat");
	run_ms(1000);

	/* A slow push: no step is large, the way is. */
	for (int x = 20000; x > 18700; x -= 100) {
		hat.b[5] = (uint8_t)x;
		hat.b[6] = (uint8_t)(x >> 8);
		take(&hat);
	}
	zassert_false(gone_idle(), "a slow push");
	run_ms(1000);
	take(&rest);
	zassert_false(gone_idle(), "letting go");
}

/* Two members, one parked and one at rest: each has its own memory. */
ZTEST(fn_report_coordinator, test_activity_is_told_apart_by_member)
{
	const struct pad a = pad(0, 20000), b = pad(0, -20000);

	take(&a);
	rx_pad(DN, kid_b, &b);
	for (int i = 0; i < 6; i++) {
		run_ms(250);
		take(&a);
		rx_pad(DN, kid_b, &b);
		k_sleep(K_MSEC(5));
	}
	zassert_true(gone_idle());
	leave(UP);
	kid_a = join_child(UP, SENDS, 0U);
	run_ms(1000);
	zassert_true(gone_idle());
	take(&a);
	zassert_false(gone_idle(), "a member that joined anew counts from the start");
}

/* The short-id goes out once per join. Every answer to a time sync is addressed to it:
 * a member that lost the NODE_INFO learns its id there. */
ZTEST(fn_report_coordinator, test_the_id_goes_out_once_and_in_every_sync)
{
	const uint16_t id = join_child(UP, SENDS, 0U);

	for (int i = 0; i < 3; i++) {
		run_ms(200);
		rx_control(UP, REMAPPR_PKT_TIME_SYNC, 9, (uint8_t[4]){0}, 4);
	}
	k_sleep(K_MSEC(20));
	zassert_equal(wire_times(UP, REMAPPR_PKT_NODE_INFO), 1);
	zassert_equal(wire_times(UP, REMAPPR_PKT_TIME_SYNC), 4);
	for (size_t i = 0; i < 4; i++) {
		zassert_equal(wire_nth(UP, REMAPPR_PKT_TIME_SYNC, i)->h.dst, id);
	}
}
