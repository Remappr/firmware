/*
 * A relay between a coordinator and a member with a gamepad: what it shows its
 * child, and what it passes on.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/function.h>
#include <remappr/node_bus.h>

#include "node_bus_internal.h"
#include "wire.h"

#define TAKES REMAPPR_NODE_CAP_FN_REPORT
#define MY_ID 5U
#define KID   6U

static size_t passed_on(void)
{
	return wire_times(UP, REMAPPR_PKT_FN_REPORT);
}

static void is_pad(size_t n, uint16_t src, const struct pad *p)
{
	const struct sent *s = wire_nth(UP, REMAPPR_PKT_FN_REPORT, n);
	struct remappr_fn_report r;

	zassert_not_null(s, "report %zu was not passed on", n);
	zassert_equal(s->h.src, src);
	zassert_ok(remappr_fn_report_decode(s->pl, s->h.len, &r));
	zassert_mem_equal(r.data, p->b, sizeof(p->b));
}

static void before(void *f)
{
	ARG_UNUSED(f);
	wire_us_per_byte = 10U;
	leave(DN2);
	leave(DN);
	leave(UP);
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, MY_ID);
	zassert_equal(join_child(DN, TAKES, KID), KID);
	wire_clear();
}
ZTEST_SUITE(fn_report_relay, NULL, wire_setup, before, NULL, NULL);

ZTEST(fn_report_relay, test_passes_a_childs_report_on)
{
	const struct pad p = pad(3, -5), q = pad(0, 0);
	const uint32_t at = remappr_node_bus_ts_now();

	rx_pad(DN, KID, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(passed_on(), 1);
	zassert_true(wire_nth(UP, REMAPPR_PKT_FN_REPORT, 0)->at_us - at <= 500U,
		     "it waited for the bus's tick");
	rx_pad(DN, KID, &q);
	k_sleep(K_MSEC(5));
	zassert_equal(passed_on(), 2);
	is_pad(0, KID, &p);
	is_pad(1, KID, &q);
	zassert_equal(wire_times(DN, REMAPPR_PKT_FN_REPORT), 0, "never back down");
	run_ms(600);
	zassert_equal(passed_on(), 2, "the member repeats, not the relay");
}

/* Two members and the relay itself at one moment: nobody's report replaces another's. */
ZTEST(fn_report_relay, test_one_slot_per_member)
{
	const struct pad old = pad(1, 1), kid = pad(1, 2), grandkid = pad(2, 3), own = pad(4, 4);

	rx_pad(DN, KID, &old);
	rx_pad(DN, KID, &kid);
	rx_pad(DN, 8U, &grandkid);
	zassert_ok(remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, own.b, sizeof(own.b)));
	k_sleep(K_MSEC(5));
	zassert_equal(passed_on(), 3);

	bool kid_seen = false, grandkid_seen = false, own_seen = false;

	for (size_t i = 0; i < 3; i++) {
		const uint16_t src = wire_nth(UP, REMAPPR_PKT_FN_REPORT, i)->h.src;

		if (src == KID) {
			is_pad(i, KID, &kid); /* the newest */
			kid_seen = true;
		} else if (src == 8U) {
			is_pad(i, 8U, &grandkid);
			grandkid_seen = true;
		} else {
			is_pad(i, MY_ID, &own);
			own_seen = true;
		}
	}
	zassert_true(kid_seen && grandkid_seen && own_seen);
}

/* The relay's own gamepad asks for the whole wire, and another member's report still
 * gets its turn after one frame. */
ZTEST(fn_report_relay, test_members_take_turns)
{
	const struct pad kid = pad(1, 1);

	wire_us_per_byte = 100U; /* 3.8 ms a report */
	for (int i = 0; i < 100; i++) {
		const struct pad own = pad((uint32_t)i + 1U, 0);

		zassert_ok(remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, own.b,
						      sizeof(own.b)));
		if (i == 20) {
			rx_pad(DN, KID, &kid);
		}
		k_sleep(K_MSEC(1));
	}
	for (size_t i = 0; i < passed_on(); i++) {
		if (wire_nth(UP, REMAPPR_PKT_FN_REPORT, i)->h.src == KID) {
			zassert_true(i <= 7U, "it waited for %zu reports", i);
			return;
		}
	}
	zassert_unreachable("the member's report never left");
}

/* More members than slots at one moment: the rest is dropped, nothing breaks. */
ZTEST(fn_report_relay, test_more_members_than_slots)
{
	const struct pad p = pad(1, 1);

	for (uint16_t id = 20; id < 26; id++) {
		rx_pad(DN, id, &p);
	}
	k_sleep(K_MSEC(10));
	zassert_equal(passed_on(), 4);
	rx_pad(DN, 25U, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(passed_on(), 5);
}

ZTEST(fn_report_relay, test_key_release_passes_a_waiting_report)
{
	const struct pad p = pad(1, 100);

	rx_key(DN, KID, 0x04, true);
	k_sleep(K_MSEC(5));
	wire_clear();
	rx_pad(DN, KID, &p);
	rx_key(DN, KID, 0x04, false);
	k_sleep(K_MSEC(5));
	zassert_equal(wire_count, 2);
	zassert_true(wire_log[0].input && !wire_log[0].ev.pressed, "the release goes first");
	is_pad(0, KID, &p);
}

/* A stream from below that asks for the whole wire does not hold up our heartbeat. */
ZTEST(fn_report_relay, test_a_stream_starves_nothing)
{
	wire_us_per_byte = 100U;
	for (int i = 0; i < 1000; i++) {
		const struct pad p = pad((uint32_t)i, 1);

		rx_pad(DN, KID, &p);
		if (i % 100 == 0) {
			rx_heartbeat(UP, 0U, 0U);
		}
		k_sleep(K_MSEC(1));
	}
	zassert_true(passed_on() > 150U, "%zu", passed_on());
	for (size_t i = 1; i < wire_times(UP, REMAPPR_PKT_HEARTBEAT); i++) {
		zassert_true(wire_nth(UP, REMAPPR_PKT_HEARTBEAT, i)->at_us -
			     wire_nth(UP, REMAPPR_PKT_HEARTBEAT, i - 1)->at_us < 75000U);
	}
	zassert_true(wire_times(UP, REMAPPR_PKT_HEARTBEAT) >= 15U);
	zassert_true(wire_times(UP, REMAPPR_PKT_TIME_SYNC) >= 4U);
}

ZTEST(fn_report_relay, test_refuses_what_is_not_the_childs)
{
	const struct pad p = pad(1, 1);
	uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD] = {REMAPPR_FN_REPORT_GAMEPAD};

	rx_pad(DN, 0U, &p);      /* no id */
	rx_pad(DN, MY_ID, &p);   /* the relay's own */
	rx_pad(DN, 0xFFU, &p);   /* outside the short-ids */
	rx_pad(DN, 0xFFFFU, &p);
	k_sleep(K_MSEC(5));
	rx_control(DN, REMAPPR_PKT_FN_REPORT, KID, pl, 0);
	rx_control(DN, REMAPPR_PKT_FN_REPORT, KID, pl, 19);
	rx_control(DN, REMAPPR_PKT_FN_REPORT, KID, pl, 21);
	k_sleep(K_MSEC(5));
	pl[0] = 3U;
	rx_control(DN, REMAPPR_PKT_FN_REPORT, KID, pl, 20);
	pl[0] = REMAPPR_FN_REPORT_GAMEPAD;
	pl[1] = 1U;
	rx_control(DN, REMAPPR_PKT_FN_REPORT, KID, pl, 20);
	k_sleep(K_MSEC(5));
	rx_pad(UP, KID, &p); /* from above */
	k_sleep(K_MSEC(20));
	zassert_equal(passed_on(), 0);
	zassert_equal(wire_times(DN, REMAPPR_PKT_FN_REPORT), 0);

	/* A child that does not say it sends them. */
	rx_hello(DN, 0U, 0U);
	rx_pad(DN, KID, &p);
	k_sleep(K_MSEC(20));
	zassert_equal(passed_on(), 0);

	/* A child that has gone. */
	leave(DN);
	rx_pad(DN, KID, &p);
	k_sleep(K_MSEC(20));
	zassert_equal(passed_on(), 0);
}

static int taken;

static void on_report(uint8_t src, const struct remappr_fn_report *r)
{
	ARG_UNUSED(src);
	ARG_UNUSED(r);
	taken++;
}

/* A relay becomes the coordinator, its port to the parent turns, and the reports
 * that waited there have nowhere to go: they must not keep the room of a new member. */
ZTEST(fn_report_relay, test_waiting_reports_make_room_in_a_coordinator)
{
	const struct pad p = pad(1, 1);

	remappr_node_bus_set_fn_report_sink(on_report);
	taken = 0;
	wire_us_per_byte = 1000U;
	rx_control(DN, REMAPPR_PKT_RUCP_RELAY, KID, (uint8_t[100]){0}, 100);
	k_sleep(K_MSEC(5)); /* flooded on: 100 ms of wire */
	for (uint16_t id = 20; id < 24; id++) {
		rx_pad(DN, id, &p);
	}
	k_sleep(K_MSEC(5));
	nb_ports[UP].dir_auto = true;
	(void)remappr_node_bus_set_main(true);
	k_sleep(K_MSEC(200));
	wire_us_per_byte = 10U;

	const uint16_t kid = join_child(DN2, TAKES, 0U);

	rx_pad(DN2, kid, &p);
	k_sleep(K_MSEC(5));

	const int got = taken;

	leave(DN2);
	(void)remappr_node_bus_set_main(false);
	k_sleep(K_MSEC(50));
	nb_ports[UP].dir_auto = false;
	remappr_node_bus_set_fn_report_sink(NULL);
	zassert_equal(got, 1, "no room for the new member");
}

/* An id that the child on another port holds. */
ZTEST(fn_report_relay, test_refuses_another_ports_id)
{
	const struct pad p = pad(1, 1);

	zassert_equal(join_child(DN2, TAKES, 8U), 8U);
	wire_clear();
	rx_pad(DN2, KID, &p);
	rx_pad(DN, 8U, &p);
	k_sleep(K_MSEC(20));
	zassert_equal(passed_on(), 0);
	rx_pad(DN2, 8U, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(passed_on(), 1);

	/* Once that child is gone, the id may be one further down the other port. */
	leave(DN2);
	rx_pad(DN, 8U, &p);
	k_sleep(K_MSEC(5));
	zassert_equal(passed_on(), 2);
}

/* A report that waits when its member goes must not follow under an id that may
 * by then be another's. */
ZTEST(fn_report_relay, test_waiting_report_goes_with_its_member)
{
	const struct pad p = pad(1, 1);

	wire_us_per_byte = 1000U; /* whatever is on the wire now holds up the rest */
	run_ms(60);
	wire_clear();
	rx_control(DN, REMAPPR_PKT_RUCP_RELAY, KID, (uint8_t[100]){0}, 100);
	k_sleep(K_MSEC(5)); /* flooded on: 100 ms of wire */
	rx_pad(DN, KID, &p);
	k_sleep(K_MSEC(5));
	leave(DN);
	k_sleep(K_MSEC(800));
	zassert_equal(passed_on(), 0);
}

/* What the child sees: the parent's answer, not the relay's own functions. */
ZTEST(fn_report_relay, test_repeats_the_parents_answer)
{
	uint32_t fn;

	rx_hello(UP, 0U, 0U);
	k_sleep(K_MSEC(200));
	zassert_false(hello_caps(DN, &fn) & TAKES);
	zassert_false(fn & REMAPPR_FN_GAMEPAD);
	zassert_true(hello_caps(UP, NULL) & TAKES, "to its parent it says it may send them");

	const struct pad p = pad(1, 1);

	rx_pad(DN, KID, &p);
	k_sleep(K_MSEC(20));
	zassert_equal(passed_on(), 0, "a parent without the bit gets none");

	wire_clear();
	rx_hello(UP, TAKES, 0U);
	k_sleep(K_MSEC(200));
	zassert_true(hello_caps(DN, &fn) & TAKES);
	zassert_false(fn & REMAPPR_FN_GAMEPAD, "a coordinator without a gamepad");

	wire_clear();
	rx_hello(UP, TAKES, REMAPPR_FN_GAMEPAD | REMAPPR_FN_POINTER);
	k_sleep(K_MSEC(200));
	zassert_true(hello_caps(DN, &fn) & TAKES);
	zassert_true(fn & REMAPPR_FN_GAMEPAD);
	zassert_false(fn & REMAPPR_FN_POINTER, "the other functions stay the relay's own");

	/* A relay with a gamepad of its own does not claim one for the coordinator. */
	struct remappr_hello hello = {.function_bits = REMAPPR_FN_KBD | REMAPPR_FN_GAMEPAD};

	rx_hello(UP, TAKES, 0U);
	k_sleep(K_MSEC(200));
	nb_fnr_hello_fill(&nb_ports[DN], &hello);
	zassert_equal(hello.function_bits, REMAPPR_FN_KBD);

	/* The parent goes: so does the answer. */
	wire_clear();
	leave(UP);
	k_sleep(K_MSEC(200));
	zassert_false(hello_caps(DN, NULL) & TAKES);
}

/* A child answers every HELLO with its own. The greeting ends after one round,
 * however fast the parent changes its mind. */
static void answer_hellos(int rounds, size_t *answered)
{
	for (int i = 0; i < rounds; i++) {
		if (wire_times(DN, REMAPPR_PKT_HELLO) > *answered) {
			(*answered)++;
			rx_hello(DN, TAKES, 0U);
		}
		k_sleep(K_MSEC(1));
	}
}

ZTEST(fn_report_relay, test_no_greeting_loop)
{
	size_t answered = 0;

	/* 500 ms of an answer that turns every 5 ms. */
	for (int i = 0; i < 100; i++) {
		rx_hello(UP, (i & 1) ? TAKES : 0U, REMAPPR_FN_GAMEPAD);
		answer_hellos(5, &answered);
	}
	zassert_true(wire_times(DN, REMAPPR_PKT_HELLO) <= 6U, "%zu HELLOs to the child",
		     wire_times(DN, REMAPPR_PKT_HELLO));
	zassert_equal(wire_times(UP, REMAPPR_PKT_HELLO), 100U, "one answer to each of the parent's");
	answer_hellos(200, &answered);
	zassert_true(hello_caps(DN, NULL) & TAKES, "the last answer is the one that stays");

	wire_clear();
	answered = 0;
	for (int i = 0; i < 10; i++) {
		answer_hellos(100, &answered);
		rx_heartbeat(UP, 0U, 0U);
		rx_heartbeat(DN, 0U, 0U);
	}
	zassert_equal(wire_times(DN, REMAPPR_PKT_HELLO), 0, "it never ended");
	zassert_equal(wire_times(UP, REMAPPR_PKT_HELLO), 0);
	zassert_true(remappr_node_bus_port_ready(DN) && remappr_node_bus_port_ready(UP));
}

/* The HELLO with the new answer is lost: it goes again until the child's heartbeat
 * says that it knows. */
ZTEST(fn_report_relay, test_lost_greeting_is_sent_again)
{
	peer_deaf[DN] = true;
	rx_hello(UP, 0U, 0U);
	run_ms(400);
	zassert_true(wire_times(DN, REMAPPR_PKT_HELLO) >= 2U);
	peer_deaf[DN] = false;
	run_ms(400);
	wire_clear();
	run_ms(1000);
	zassert_equal(wire_times(DN, REMAPPR_PKT_HELLO), 0, "it knows, and still we greet");
}

/* The child greets by itself just before ours reaches it, and ours is lost. Its
 * HELLO looks like the answer to ours, but it holds the old one. */
ZTEST(fn_report_relay, test_crossing_greeting_is_no_answer)
{
	peer_deaf[DN] = true;
	rx_hello(UP, 0U, 0U);
	k_sleep(K_MSEC(5));
	zassert_equal(wire_times(DN, REMAPPR_PKT_HELLO), 1);
	rx_hello(DN, TAKES, 0U);
	k_sleep(K_MSEC(5));
	peer_deaf[DN] = false;
	wire_clear();
	run_ms(1000);
	zassert_equal(wire_times(DN, REMAPPR_PKT_HELLO), 1, "the child was never told");
	zassert_false(hello_caps(DN, NULL) & TAKES);
}

/* A child that cannot send reports has no use for the answer. */
ZTEST(fn_report_relay, test_old_child_is_left_alone)
{
	rx_hello(DN, 0U, 0U);
	k_sleep(K_MSEC(5));
	rx_hello(UP, 0U, 0U);
	run_ms(1000);
	zassert_equal(wire_times(DN, REMAPPR_PKT_HELLO), 0);
}

/* A throttle left anywhere repeats for ever. It must not keep the relay awake. */
ZTEST(fn_report_relay, test_only_a_change_is_activity)
{
	const struct pad parked = pad(0, 20000), button = pad(1, 20000);

	run_ms(1000);
	zassert_true(gone_idle());
	rx_pad(DN, KID, &parked);
	k_sleep(K_MSEC(5));
	zassert_false(gone_idle(), "a new state is activity");
	for (int i = 0; i < 6; i++) {
		run_ms(250);
		rx_pad(DN, KID, &parked);
		k_sleep(K_MSEC(5));
	}
	zassert_equal(passed_on(), 7, "repeats are passed on all the same");
	zassert_true(gone_idle(), "a repeat kept the relay awake");
	rx_pad(DN, KID, &button);
	k_sleep(K_MSEC(5));
	zassert_false(gone_idle());

	/* A member that joins anew under the same id counts from the start. */
	zassert_equal(join_child(DN, TAKES, KID), KID);
	run_ms(1000);
	zassert_true(gone_idle());
	rx_pad(DN, KID, &button);
	k_sleep(K_MSEC(5));
	zassert_false(gone_idle());
}
