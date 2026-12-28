/*
 * A relay without the packet, as every image before it: a function report ends
 * there, whichever side it comes from, and its child is not told to send any.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/function.h>
#include <remappr/node_bus.h>

#include "wire.h"

ZTEST_SUITE(fn_report_old_relay, NULL, wire_setup, NULL, NULL, NULL);

ZTEST(fn_report_old_relay, test_passes_nothing_and_loops_nothing)
{
	const struct pad p = pad(1, 1);

	join_parent(REMAPPR_NODE_CAP_FN_REPORT, REMAPPR_FN_GAMEPAD, 5U);
	zassert_equal(join_child(DN, REMAPPR_NODE_CAP_FN_REPORT, 6U), 6U);
	wire_clear();
	rx_hello(UP, REMAPPR_NODE_CAP_FN_REPORT, REMAPPR_FN_GAMEPAD);
	k_sleep(K_MSEC(200));
	zassert_false(hello_caps(UP, NULL) & REMAPPR_NODE_CAP_FN_REPORT);
	zassert_equal(wire_times(DN, REMAPPR_PKT_HELLO), 0);

	rx_pad(DN, 6U, &p); /* a child that sends it all the same */
	k_sleep(K_MSEC(5));
	rx_pad(UP, 6U, &p);
	run_ms(500);
	zassert_equal(wire_times(UP, REMAPPR_PKT_FN_REPORT), 0);
	zassert_equal(wire_times(DN, REMAPPR_PKT_FN_REPORT), 0);
	zassert_true(remappr_node_bus_port_ready(UP) && remappr_node_bus_port_ready(DN));
}
