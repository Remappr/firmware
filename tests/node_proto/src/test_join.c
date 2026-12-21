/*
 * node_proto join FSM — the §12 join pipeline: debounce, HELLO + version
 * negotiation, short-ID assignment, time-sync, config-hash check / CONFIG_SYNC,
 * READY, auto-crossover retry, version-incompatible idle, and stuck-key release
 * on departure (rule 21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/node_proto.h>

static const struct remappr_join_config CFG = {
	.debounce_ms = 30,
	.hello_timeout_ms = 50,
	.local_proto_min = 1,
	.local_proto_max = 2,
	.assign_short_id = 0x07,
	.local_config_hash = 0xABCD1234u,
};

static struct remappr_hello peer_hello(uint16_t vmin, uint16_t vmax)
{
	struct remappr_hello h = {
		.proto_min = vmin, .proto_max = vmax,
		.caps = REMAPPR_NODE_CAP_RGB, .port_count = 1,
		.max_baud = 1000000, .uid_len = 2, .uid = {0xAA, 0xBB},
	};
	return h;
}

/* Drive a join from IDLE up to (but not including) the config-hash check.
 * Returns at REMAPPR_JOIN_CONFIG_CHECK with short-ID assigned + time synced. */
static void advance_to_config_check(struct remappr_join *j, uint32_t *t)
{
	struct remappr_hello hello = peer_hello(1, 3);
	uint32_t act;

	zassert_equal(remappr_join_detect(j, true, *t), REMAPPR_JOIN_ACT_NONE);

	/* Still debouncing before the window elapses. */
	*t += 10;
	zassert_equal(remappr_join_tick(j, *t), REMAPPR_JOIN_ACT_NONE);

	*t += 30; /* past debounce */
	zassert_equal(remappr_join_tick(j, *t), REMAPPR_JOIN_ACT_OPEN_AND_HELLO);

	act = remappr_join_hello(j, &hello, *t);
	zassert_equal(act, REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID |
				   REMAPPR_JOIN_ACT_START_TIME_SYNC);
	zassert_equal(j->short_id, 0x07);
	zassert_equal(j->negotiated_ver, 2, "highest common of [1,2]/[1,3]");

	zassert_equal(remappr_join_time_synced(j, *t), REMAPPR_JOIN_ACT_NONE);
}

ZTEST(node_proto_join, test_happy_path_matching_config)
{
	struct remappr_join j;
	uint32_t t = 1000;

	remappr_join_init(&j, &CFG);
	advance_to_config_check(&j, &t);

	/* Matching hash -> straight to READY, no CONFIG_SYNC. */
	zassert_equal(remappr_join_config_hash(&j, 0xABCD1234u, t),
		      REMAPPR_JOIN_ACT_MARK_READY);
	zassert_true(remappr_join_is_ready(&j));
}

/* HIL 2026-12-21: a live child that missed its NODE_INFO heartbeats on, so only
 * a timeout ends the join. */
ZTEST(node_proto_join, test_lost_step_stalls)
{
	struct remappr_join j;
	struct remappr_hello hello = peer_hello(1, 3);
	uint32_t t = UINT32_MAX - 500U; /* the deadline wraps */

	remappr_join_init(&j, &CFG);
	(void)remappr_join_detect(&j, true, t);
	(void)remappr_join_tick(&j, t + 40U);
	zassert_false(remappr_join_stalled(&j, t + 40U), "HELLO_WAIT has its own timeout");
	(void)remappr_join_hello(&j, &hello, t + 40U);
	t += 40U + REMAPPR_JOIN_STEP_MS;
	zassert_false(remappr_join_stalled(&j, t - 1U));
	zassert_true(remappr_join_stalled(&j, t), "no SYNC_REQ came");

	(void)remappr_join_time_synced(&j, t);
	zassert_false(remappr_join_stalled(&j, t), "the next step has its own time");
	zassert_true(remappr_join_stalled(&j, t + REMAPPR_JOIN_STEP_MS), "no config hash came");
	(void)remappr_join_config_hash(&j, CFG.local_config_hash, t);
	zassert_false(remappr_join_stalled(&j, t + 100000U), "READY never stalls");
}

ZTEST(node_proto_join, test_happy_path_config_mismatch)
{
	struct remappr_join j;
	uint32_t t = 0;

	remappr_join_init(&j, &CFG);
	advance_to_config_check(&j, &t);

	/* Mismatched hash -> pull config, then READY on completion. */
	zassert_equal(remappr_join_config_hash(&j, 0xDEADBEEFu, t),
		      REMAPPR_JOIN_ACT_REQUEST_CONFIG_SYNC);
	zassert_false(remappr_join_is_ready(&j));
	zassert_equal(remappr_join_config_synced(&j, t),
		      REMAPPR_JOIN_ACT_MARK_READY);
	zassert_true(remappr_join_is_ready(&j));
}

ZTEST(node_proto_join, test_version_incompatible_goes_idle)
{
	struct remappr_join j;
	uint32_t t = 0;
	struct remappr_hello hello = peer_hello(5, 6); /* disjoint from [1,2] */

	remappr_join_init(&j, &CFG);
	remappr_join_detect(&j, true, t);
	t += 40;
	remappr_join_tick(&j, t); /* -> HELLO_WAIT */

	zassert_equal(remappr_join_hello(&j, &hello, t),
		      REMAPPR_JOIN_ACT_GO_INCOMPATIBLE);
	zassert_false(remappr_join_is_ready(&j));
	zassert_equal(j.state, REMAPPR_JOIN_INCOMPATIBLE);

	/* Unplug clears it back to IDLE. */
	zassert_equal(remappr_join_detect(&j, false, t), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(j.state, REMAPPR_JOIN_IDLE);
}

ZTEST(node_proto_join, test_hello_timeout_auto_crossover)
{
	struct remappr_join j;
	uint32_t t = 0;
	struct remappr_hello hello = peer_hello(1, 1);

	remappr_join_init(&j, &CFG);
	remappr_join_detect(&j, true, t);
	t += 40;
	zassert_equal(remappr_join_tick(&j, t), REMAPPR_JOIN_ACT_OPEN_AND_HELLO);

	/* First HELLO timeout -> swap polarity and retry. */
	t += 60;
	zassert_equal(remappr_join_tick(&j, t), REMAPPR_JOIN_ACT_SWAP_AND_RETRY);
	zassert_equal(j.state, REMAPPR_JOIN_HELLO_WAIT);

	/* A HELLO on the swapped polarity now completes negotiation. */
	zassert_equal(remappr_join_hello(&j, &hello, t),
		      REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID |
			      REMAPPR_JOIN_ACT_START_TIME_SYNC);
	zassert_equal(j.negotiated_ver, 1);
}

ZTEST(node_proto_join, test_hello_timeout_twice_abandons)
{
	struct remappr_join j;
	uint32_t t = 0;

	remappr_join_init(&j, &CFG);
	remappr_join_detect(&j, true, t);
	t += 40;
	remappr_join_tick(&j, t); /* OPEN_AND_HELLO */
	t += 60;
	remappr_join_tick(&j, t); /* SWAP_AND_RETRY */
	t += 60;
	/* Second timeout with no HELLO -> give up to IDLE. */
	zassert_equal(remappr_join_tick(&j, t), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(j.state, REMAPPR_JOIN_IDLE);
}

ZTEST(node_proto_join, test_departure_from_ready_releases_keys)
{
	struct remappr_join j;
	uint32_t t = 500;

	remappr_join_init(&j, &CFG);
	advance_to_config_check(&j, &t);
	remappr_join_config_hash(&j, 0xABCD1234u, t);
	zassert_true(remappr_join_is_ready(&j));

	/* Unplug while READY MUST synthesize releases (rule 21). */
	zassert_equal(remappr_join_detect(&j, false, t),
		      REMAPPR_JOIN_ACT_SYNTHESIZE_RELEASES);
	zassert_equal(j.state, REMAPPR_JOIN_IDLE);
}

ZTEST(node_proto_join, test_departure_pre_ready_no_release)
{
	struct remappr_join j;
	uint32_t t = 0;

	remappr_join_init(&j, &CFG);
	remappr_join_detect(&j, true, t);
	t += 40;
	remappr_join_tick(&j, t); /* HELLO_WAIT, no keys possible yet */

	/* Pre-READY ports never registered keys -> no release needed. */
	zassert_equal(remappr_join_detect(&j, false, t), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(j.state, REMAPPR_JOIN_IDLE);
}

ZTEST(node_proto_join, test_events_ignored_in_wrong_state)
{
	struct remappr_join j;

	remappr_join_init(&j, &CFG);
	/* All progress events are no-ops from IDLE. */
	struct remappr_hello hello = peer_hello(1, 1);

	zassert_equal(remappr_join_hello(&j, &hello, 0), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(remappr_join_time_synced(&j, 0), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(remappr_join_config_hash(&j, 0, 0), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(remappr_join_config_synced(&j, 0), REMAPPR_JOIN_ACT_NONE);
	zassert_equal(j.state, REMAPPR_JOIN_IDLE);
}

ZTEST(node_proto_join, test_detect_bounce_during_debounce)
{
	struct remappr_join j;
	uint32_t t = 0;

	remappr_join_init(&j, &CFG);
	remappr_join_detect(&j, true, t); /* -> DEBOUNCE, deadline t+30 */

	/* A redundant assert mid-debounce must not restart the window. */
	t += 10;
	zassert_equal(remappr_join_detect(&j, true, t), REMAPPR_JOIN_ACT_NONE);
	t += 25; /* 35 ms total >= 30 ms original deadline */
	zassert_equal(remappr_join_tick(&j, t), REMAPPR_JOIN_ACT_OPEN_AND_HELLO);
}

ZTEST_SUITE(node_proto_join, NULL, NULL, NULL, NULL, NULL);
