/*
 * node_proto forwarding decision (§11): input flows to the main, control is
 * dst-routed with a hop-limit TTL, broadcast floods, and loops are cut when the
 * TTL reaches zero.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/node_proto.h>

ZTEST(node_proto_forward, test_input_event_routing)
{
	zassert_equal(remappr_forward_input(true), REMAPPR_FWD_CONSUME);
	zassert_equal(remappr_forward_input(false), REMAPPR_FWD_FORWARD);
}

ZTEST(node_proto_forward, test_control_unicast_to_us)
{
	struct remappr_ctrl_header h = {.dst = 0x0042, .hop_limit = 5};

	zassert_equal(remappr_forward_control(&h, 0x0042), REMAPPR_FWD_CONSUME);
	zassert_equal(h.hop_limit, 5, "consume must not touch the TTL");
}

ZTEST(node_proto_forward, test_control_unicast_to_other_forwards_and_decrements)
{
	struct remappr_ctrl_header h = {.dst = 0x0099, .hop_limit = 3};

	zassert_equal(remappr_forward_control(&h, 0x0042), REMAPPR_FWD_FORWARD);
	zassert_equal(h.hop_limit, 2, "forward must decrement the TTL");
}

ZTEST(node_proto_forward, test_control_ttl_expired_drops)
{
	struct remappr_ctrl_header h = {.dst = 0x0099, .hop_limit = 0};

	zassert_equal(remappr_forward_control(&h, 0x0042), REMAPPR_FWD_DROP);
	zassert_equal(h.hop_limit, 0);
}

ZTEST(node_proto_forward, test_control_broadcast_floods_and_decrements)
{
	struct remappr_ctrl_header h = {.dst = REMAPPR_CTRL_BROADCAST,
				       .hop_limit = 2};

	zassert_equal(remappr_forward_control(&h, 0x0042), REMAPPR_FWD_FLOOD);
	zassert_equal(h.hop_limit, 1);
}

ZTEST(node_proto_forward, test_control_broadcast_ttl_zero_consumes_only)
{
	struct remappr_ctrl_header h = {.dst = REMAPPR_CTRL_BROADCAST,
				       .hop_limit = 0};

	/* Still ours to deliver, but no further flooding. */
	zassert_equal(remappr_forward_control(&h, 0x0042), REMAPPR_FWD_CONSUME);
	zassert_equal(h.hop_limit, 0);
}

ZTEST(node_proto_forward, test_control_multihop_decrement_chain)
{
	struct remappr_ctrl_header h = {.dst = 0x0099, .hop_limit = 3};

	/* Three relays then the next would expire. */
	zassert_equal(remappr_forward_control(&h, 1), REMAPPR_FWD_FORWARD);
	zassert_equal(remappr_forward_control(&h, 2), REMAPPR_FWD_FORWARD);
	zassert_equal(remappr_forward_control(&h, 3), REMAPPR_FWD_FORWARD);
	zassert_equal(h.hop_limit, 0);
	zassert_equal(remappr_forward_control(&h, 4), REMAPPR_FWD_DROP);
}

ZTEST_SUITE(node_proto_forward, NULL, NULL, NULL, NULL, NULL);
