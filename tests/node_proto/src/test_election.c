/*
 * Election (§6) tests: score comparison, ELECTION_OFFER / BEACON serde (with
 * golden byte vectors), and the FSM — campaign win, losing candidate, stronger
 * candidate reassertion, stale-epoch discard, beacon-driven demotion, and
 * heartbeat-loss failover.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_election.h>

/* ---- helpers ------------------------------------------------------------- */

static struct remappr_election_score score(uint8_t xport, uint8_t prio,
					   bool crc, const uint8_t *uid,
					   uint8_t uid_len)
{
	struct remappr_election_score s = {0};

	s.transport_class = xport;
	s.config_priority = prio;
	s.config_crc_valid = crc;
	s.uid_len = uid_len;
	memcpy(s.uid, uid, uid_len);
	return s;
}

static struct remappr_election_config cfg_make(struct remappr_election_score self,
					       uint16_t id)
{
	struct remappr_election_config c = {0};

	c.self = self;
	c.my_node_id = id;
	c.t_elect_ms = 100;
	c.heartbeat_ms = 100;
	c.heartbeat_miss_limit = 3;
	return c;
}

/* ---- score comparison ---------------------------------------------------- */

ZTEST(election, test_score_cmp_lexicographic)
{
	const uint8_t uid_a[] = {0x01, 0x02};
	const uint8_t uid_b[] = {0x01, 0x03};

	/* transport class dominates everything else. */
	struct remappr_election_score usb = score(REMAPPR_XPORT_USB, 0, false,
						  uid_b, sizeof(uid_b));
	struct remappr_election_score ble = score(REMAPPR_XPORT_BLE, 9, true,
						  uid_a, sizeof(uid_a));
	zassert_true(remappr_election_score_cmp(&usb, &ble) > 0,
		     "USB must beat BLE regardless of other fields");

	/* same transport -> config_priority. */
	struct remappr_election_score p_hi = score(REMAPPR_XPORT_BLE, 5, false,
						   uid_b, sizeof(uid_b));
	struct remappr_election_score p_lo = score(REMAPPR_XPORT_BLE, 1, true,
						   uid_a, sizeof(uid_a));
	zassert_true(remappr_election_score_cmp(&p_hi, &p_lo) > 0,
		     "higher config_priority wins");

	/* same prio -> config_crc_valid. */
	struct remappr_election_score c_yes = score(REMAPPR_XPORT_BLE, 5, true,
						    uid_b, sizeof(uid_b));
	struct remappr_election_score c_no = score(REMAPPR_XPORT_BLE, 5, false,
						   uid_a, sizeof(uid_a));
	zassert_true(remappr_election_score_cmp(&c_yes, &c_no) > 0,
		     "valid config beats invalid");

	/* final tiebreak -> LOWEST uid wins (inverted). */
	struct remappr_election_score u_lo = score(REMAPPR_XPORT_BLE, 5, true,
						   uid_a, sizeof(uid_a));
	struct remappr_election_score u_hi = score(REMAPPR_XPORT_BLE, 5, true,
						   uid_b, sizeof(uid_b));
	zassert_true(remappr_election_score_cmp(&u_lo, &u_hi) > 0,
		     "lowest UID wins the tiebreak");
	zassert_equal(remappr_election_score_cmp(&u_lo, &u_lo), 0,
		      "identical scores compare equal");
}

/* ---- serde + golden vectors ---------------------------------------------- */

ZTEST(election, test_offer_serde_golden)
{
	const uint8_t uid[] = {0xAA, 0xBB, 0xCC};
	struct remappr_election_offer o = {
		.epoch = 0x0102,
		.score = score(REMAPPR_XPORT_USB, 5, true, uid, sizeof(uid)),
	};
	const uint8_t golden[] = {
		0x02, 0x01,       /* epoch LE */
		0x03,             /* transport USB */
		0x05,             /* config_priority */
		0x01,             /* flags: crc_valid */
		0x03,             /* uid_len */
		0xAA, 0xBB, 0xCC, /* uid */
	};
	uint8_t buf[32];
	int n = remappr_election_offer_encode(&o, buf, sizeof(buf));

	zassert_equal(n, (int)sizeof(golden), "offer length");
	zassert_mem_equal(buf, golden, sizeof(golden), "offer bytes");

	struct remappr_election_offer back;
	zassert_equal(remappr_election_offer_decode(buf, (size_t)n, &back),
		      REMAPPR_NP_OK);
	zassert_equal(back.epoch, o.epoch);
	zassert_equal(remappr_election_score_cmp(&back.score, &o.score), 0,
		      "decoded score round-trips");

	/* bounds */
	zassert_equal(remappr_election_offer_decode(buf, 5, &back),
		      REMAPPR_NP_ETOOSHORT);
	zassert_equal(remappr_election_offer_encode(&o, buf, 4),
		      REMAPPR_NP_ENOSPC);
}

ZTEST(election, test_beacon_serde_golden)
{
	struct remappr_beacon b = {.epoch = 0x0102, .root = 0x0007, .depth = 2};
	const uint8_t golden[] = {0x02, 0x01, 0x07, 0x00, 0x02};
	uint8_t buf[8];
	int n = remappr_beacon_encode(&b, buf, sizeof(buf));

	zassert_equal(n, REMAPPR_BEACON_WIRE);
	zassert_mem_equal(buf, golden, sizeof(golden), "beacon bytes");

	struct remappr_beacon back;
	zassert_equal(remappr_beacon_decode(buf, (size_t)n, &back), REMAPPR_NP_OK);
	zassert_equal(back.epoch, b.epoch);
	zassert_equal(back.root, b.root);
	zassert_equal(back.depth, b.depth);
	zassert_equal(remappr_beacon_decode(buf, 4, &back), REMAPPR_NP_ETOOSHORT);
}

/* ---- FSM ----------------------------------------------------------------- */

ZTEST(election, test_uncontested_candidate_becomes_main)
{
	const uint8_t uid[] = {0x05};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_USB, 0, true, uid, 1), 1);
	struct remappr_election e;
	uint32_t act;

	remappr_election_init(&e, &cfg);
	act = remappr_election_start(&e, 0);
	zassert_true(act & REMAPPR_ELECT_ACT_BROADCAST_OFFER, "should campaign");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_CANDIDATE);
	zassert_equal(remappr_election_epoch(&e), 1, "epoch bumped on start");

	/* No better offer before T_elect -> win. */
	zassert_equal(remappr_election_tick(&e, 50), REMAPPR_ELECT_ACT_NONE);
	act = remappr_election_tick(&e, 100);
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_MAIN, "win at T_elect");
	zassert_true(act & REMAPPR_ELECT_ACT_FLOOD_BEACON);
	zassert_true(act & REMAPPR_ELECT_ACT_SEND_HEARTBEAT);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_MAIN);
	zassert_equal(remappr_election_role(&e), REMAPPR_ROLE_CLUSTER_MAIN);

	/* Main heartbeats periodically. */
	zassert_equal(remappr_election_tick(&e, 150), REMAPPR_ELECT_ACT_NONE);
	zassert_true(remappr_election_tick(&e, 200) &
		     REMAPPR_ELECT_ACT_SEND_HEARTBEAT);
}

ZTEST(election, test_weaker_candidate_yields)
{
	const uint8_t my_uid[] = {0x09};
	const uint8_t hi_uid[] = {0x01};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_BLE, 0, true, my_uid, 1), 2);
	struct remappr_election e;

	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);

	/* A stronger (USB) offer arrives in our epoch. */
	struct remappr_election_offer better = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_USB, 0, true, hi_uid, 1),
	};
	zassert_equal(remappr_election_rx_offer(&e, &better, 20),
		      REMAPPR_ELECT_ACT_NONE, "no reassert when out-scored");

	/* At T_elect we are not best -> satellite, not main. */
	uint32_t act = remappr_election_tick(&e, 100);
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_SATELLITE);
	zassert_false(act & REMAPPR_ELECT_ACT_BECOME_MAIN);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_SATELLITE);
	zassert_equal(remappr_election_role(&e),
		      REMAPPR_ROLE_SATELLITE | REMAPPR_ROLE_ROUTER);
}

ZTEST(election, test_stronger_candidate_reasserts_and_discards_stale)
{
	const uint8_t my_uid[] = {0x01};
	const uint8_t lo_uid[] = {0x09};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_USB, 0, true, my_uid, 1), 3);
	struct remappr_election e;

	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);

	/* A weaker same-epoch offer -> we reassert our candidacy. */
	struct remappr_election_offer weaker = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_BLE, 0, false, lo_uid, 1),
	};
	zassert_true(remappr_election_rx_offer(&e, &weaker, 10) &
		     REMAPPR_ELECT_ACT_BROADCAST_OFFER, "reassert vs weaker");

	/* A stale (older-epoch) offer is ignored outright. */
	struct remappr_election_offer stale = {
		.epoch = 0, /* < current epoch */
		.score = score(REMAPPR_XPORT_USB, 9, true, lo_uid, 1),
	};
	zassert_equal(remappr_election_rx_offer(&e, &stale, 20),
		      REMAPPR_ELECT_ACT_NONE, "stale epoch discarded");

	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);
}

ZTEST(election, test_higher_epoch_beacon_demotes_main)
{
	const uint8_t uid[] = {0x04};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_USB, 0, true, uid, 1), 5);
	struct remappr_election e;

	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);
	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);

	/* A beacon from another root in a higher epoch supersedes us — we must
	 * demote AND release our host's keys (never leave it stuck). */
	struct remappr_beacon b = {
		.epoch = (uint16_t)(remappr_election_epoch(&e) + 1),
		.root = 9,
		.depth = 0,
	};
	uint32_t act = remappr_election_rx_beacon(&e, &b, 150);
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_SATELLITE);
	zassert_true(act & REMAPPR_ELECT_ACT_HID_RELEASE_ALL,
		     "demoting main releases host keys");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_SATELLITE);
	zassert_equal(remappr_election_epoch(&e), b.epoch, "adopt newer epoch");
}

ZTEST(election, test_heartbeat_loss_triggers_failover)
{
	const uint8_t uid[] = {0x07};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_NONE, 0, true, uid, 1), 6);
	struct remappr_election e;

	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);

	/* Lose to a main via a same-epoch beacon -> satellite. */
	struct remappr_beacon b = {
		.epoch = remappr_election_epoch(&e), .root = 2, .depth = 1,
	};
	zassert_true(remappr_election_rx_beacon(&e, &b, 100) &
		     REMAPPR_ELECT_ACT_BECOME_SATELLITE);

	/* Heartbeats keep us following. */
	zassert_equal(remappr_election_rx_heartbeat(&e, b.epoch, 150),
		      REMAPPR_ELECT_ACT_NONE);
	zassert_equal(remappr_election_tick(&e, 200), REMAPPR_ELECT_ACT_NONE,
		      "still within heartbeat budget");

	/* 3 missed heartbeats (300 ms) after last contact -> failover. */
	uint16_t prev_epoch = remappr_election_epoch(&e);
	uint32_t act = remappr_election_tick(&e, 150 + 300);
	zassert_true(act & REMAPPR_ELECT_ACT_BROADCAST_OFFER, "re-elect on loss");
	zassert_true(act & REMAPPR_ELECT_ACT_SYNTHESIZE_RELEASES,
		     "failover reseeds behavior state");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_CANDIDATE);
	zassert_equal(remappr_election_epoch(&e), (uint16_t)(prev_epoch + 1),
		      "failover bumps epoch");
}

ZTEST(election, test_rx_offer_higher_epoch_joins_new_election)
{
	const uint8_t uid[] = {0x02};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_USB, 0, true, uid, 1), 7);
	struct remappr_election e;

	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0); /* epoch 1, candidate */

	/* A higher-epoch offer with a weaker score: we adopt the epoch and,
	 * being stronger, campaign in it. */
	const uint8_t lo[] = {0x09};
	struct remappr_election_offer o = {
		.epoch = 5,
		.score = score(REMAPPR_XPORT_BLE, 0, false, lo, 1),
	};
	uint32_t act = remappr_election_rx_offer(&e, &o, 30);
	zassert_true(act & REMAPPR_ELECT_ACT_BROADCAST_OFFER);
	zassert_equal(remappr_election_epoch(&e), 5, "adopt higher epoch");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_CANDIDATE);
}

ZTEST_SUITE(election, NULL, NULL, NULL, NULL, NULL);
