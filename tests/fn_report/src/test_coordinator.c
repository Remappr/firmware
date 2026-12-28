/*
 * A coordinator with two children, and what it takes from them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_bus.h>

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

/* A coordinator has nobody to send its own state to. */
ZTEST(fn_report_coordinator, test_sends_none_itself)
{
	const struct pad p = pad(1, 7);

	zassert_equal(remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, p.b, sizeof(p.b)),
		      -ENODEV);
}
