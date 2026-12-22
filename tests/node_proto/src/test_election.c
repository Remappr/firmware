/*
 * Election (§6) tests: score comparison, ELECTION_OFFER / BEACON serde (with
 * golden byte vectors), and the FSM — campaign win, losing candidate, stronger
 * candidate reassertion, stale-epoch discard, beacon-driven demotion, and
 * heartbeat-loss failover.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

	/* At T_elect we are not best -> follower, not main. */
	uint32_t act = remappr_election_tick(&e, 100);
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_FOLLOWER);
	zassert_false(act & REMAPPR_ELECT_ACT_BECOME_MAIN);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_FOLLOWER);
	zassert_equal(remappr_election_role(&e),
		      REMAPPR_ROLE_FOLLOWER | REMAPPR_ROLE_ROUTER);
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
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_FOLLOWER);
	zassert_true(act & REMAPPR_ELECT_ACT_HID_RELEASE_ALL,
		     "demoting main releases host keys");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_FOLLOWER);
	zassert_equal(remappr_election_epoch(&e), b.epoch, "adopt newer epoch");
}

/* Two halves that each elected themselves in the same epoch while apart (a radio
 * peer link was down) must end with one main once they hear each other. */
ZTEST(election, test_two_mains_in_one_epoch_settle)
{
	const uint8_t uid_a[] = {0x04};
	const uint8_t uid_b[] = {0x05};
	struct remappr_election_config cfg[2] = {
		cfg_make(score(REMAPPR_XPORT_USB, 0, true, uid_a, 1), 5),
		cfg_make(score(REMAPPR_XPORT_NONE, 0, true, uid_b, 1), 9),
	};
	struct remappr_election e[2];

	for (int i = 0; i < 2; i++) {
		cfg[i].demotion_delay_ms = 1000;
		remappr_election_init(&e[i], &cfg[i]);
		remappr_election_start(&e[i], 0);
		zassert_true(remappr_election_tick(&e[i], 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);
	}
	zassert_equal(remappr_election_epoch(&e[0]), remappr_election_epoch(&e[1]));

	for (uint32_t t = 150; t <= 1300; t += 50) {
		for (int i = 0; i < 2; i++) {
			(void)remappr_election_tick(&e[i], t);
			if (remappr_election_state_get(&e[i]) != REMAPPR_ELECT_MAIN) {
				continue; /* only a main beacons */
			}
			const struct remappr_beacon b = {
				.epoch = remappr_election_epoch(&e[i]),
				.root = cfg[i].my_node_id,
			};

			if (remappr_election_rx_beacon(&e[1 - i], &b, t) &
			    REMAPPR_ELECT_ACT_BROADCAST_OFFER) {
				const struct remappr_election_offer o = {
					.epoch = remappr_election_epoch(&e[1 - i]),
					.score = cfg[1 - i].self,
				};

				(void)remappr_election_rx_offer(&e[i], &o, t);
			}
		}
	}
	zassert_equal(remappr_election_state_get(&e[0]), REMAPPR_ELECT_MAIN,
		      "the half with the host link leads");
	zassert_equal(remappr_election_state_get(&e[1]), REMAPPR_ELECT_FOLLOWER,
		      "the other one follows");
}

ZTEST(election, test_heartbeat_loss_triggers_failover)
{
	const uint8_t uid[] = {0x07};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_NONE, 0, true, uid, 1), 6);
	struct remappr_election e;

	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);

	/* Lose to a main via a same-epoch beacon -> follower. */
	struct remappr_beacon b = {
		.epoch = remappr_election_epoch(&e), .root = 2, .depth = 1,
	};
	zassert_true(remappr_election_rx_beacon(&e, &b, 100) &
		     REMAPPR_ELECT_ACT_BECOME_FOLLOWER);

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

/* ---- MAIN_HANDOVER serde (§6) -------------------------------------------- */

ZTEST(election, test_handover_serde_golden)
{
	struct remappr_main_handover h = {
		.epoch = 0x0102,
		.active_layers = 0x00000005, /* layers 0 and 2 active */
		.pending_count = 1,
		.pending = {{.key_id = 0x0010, .kind = REMAPPR_HO_KIND_TAP_HOLD}},
		.pressed_count = 2,
		.pressed = {0x0004, 0x0005}, /* HID 'a','b' held */
	};
	const uint8_t golden[] = {
		0x02, 0x01,             /* epoch LE */
		0x05, 0x00, 0x00, 0x00, /* active_layers LE */
		0x01,                   /* pending_count */
		0x10, 0x00, 0x01,       /* pending[0]: key_id LE, kind */
		0x02,                   /* pressed_count */
		0x04, 0x00, 0x05, 0x00, /* pressed[0..1] LE */
	};
	uint8_t buf[64];
	int n = remappr_main_handover_encode(&h, buf, sizeof(buf));

	zassert_equal(n, (int)sizeof(golden), "handover length");
	zassert_mem_equal(buf, golden, sizeof(golden), "handover bytes");

	struct remappr_main_handover back;
	zassert_equal(remappr_main_handover_decode(buf, (size_t)n, &back),
		      REMAPPR_NP_OK);
	zassert_equal(back.epoch, h.epoch);
	zassert_equal(back.active_layers, h.active_layers);
	zassert_equal(back.pending_count, 1);
	zassert_equal(back.pending[0].key_id, 0x0010);
	zassert_equal(back.pending[0].kind, REMAPPR_HO_KIND_TAP_HOLD);
	zassert_equal(back.pressed_count, 2);
	zassert_equal(back.pressed[0], 0x0004);
	zassert_equal(back.pressed[1], 0x0005);

	/* Empty sets round-trip at the minimum wire length. */
	struct remappr_main_handover empty = {.epoch = 7};
	n = remappr_main_handover_encode(&empty, buf, sizeof(buf));
	zassert_equal(n, REMAPPR_HANDOVER_WIRE_MIN, "empty handover length");

	/* bounds: truncated pressed block, undersized header, undersized out. */
	zassert_equal(remappr_main_handover_decode(buf, REMAPPR_HANDOVER_WIRE_MIN - 1,
						   &back),
		      REMAPPR_NP_ETOOSHORT);
	zassert_equal(remappr_main_handover_encode(&h, buf, 6), REMAPPR_NP_ENOSPC);

	/* Over-limit counts are rejected by encode. */
	h.pending_count = REMAPPR_HANDOVER_MAX_PENDING + 1;
	zassert_equal(remappr_main_handover_encode(&h, buf, sizeof(buf)),
		      REMAPPR_NP_EINVAL);
}

/* ---- hysteresis: candidacy gate (§6) ------------------------------------- */

ZTEST(election, test_candidacy_gate_requires_stable_link)
{
	const uint8_t uid[] = {0x05};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_USB, 0, true, uid, 1), 1);
	struct remappr_election e;

	cfg.candidacy_stable_ms = 500;
	remappr_election_init(&e, &cfg);

	/* Link down -> cannot campaign; start() is a no-op. */
	zassert_false(remappr_election_can_campaign(&e, 0));
	zassert_equal(remappr_election_start(&e, 0), REMAPPR_ELECT_ACT_NONE,
		      "no campaign while link down");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_IDLE);

	/* Link up but not yet stable for 500 ms. */
	remappr_election_link_up(&e, 100);
	zassert_false(remappr_election_can_campaign(&e, 300), "200 ms < 500 ms");
	zassert_equal(remappr_election_start(&e, 300), REMAPPR_ELECT_ACT_NONE);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_IDLE);

	/* Stable >= 500 ms -> may campaign. */
	zassert_true(remappr_election_can_campaign(&e, 600), "500 ms stable");
	zassert_true(remappr_election_start(&e, 700) & REMAPPR_ELECT_ACT_BROADCAST_OFFER);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_CANDIDATE);

	/* A flap resets the stability clock. */
	struct remappr_election e2;
	remappr_election_init(&e2, &cfg);
	remappr_election_link_up(&e2, 100);
	remappr_election_link_down(&e2, 200);
	remappr_election_link_up(&e2, 250);
	zassert_false(remappr_election_can_campaign(&e2, 600),
		      "clock restarts after a flap (350 ms < 500 ms)");
}

/* ---- hysteresis: delayed, mandatory-release voluntary handover (§6) ------- */

ZTEST(election, test_voluntary_demotion_is_delayed)
{
	const uint8_t my_uid[] = {0x09};
	const uint8_t hi_uid[] = {0x01};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_BLE, 0, true, my_uid, 1), 1);
	struct remappr_election e;

	cfg.demotion_delay_ms = 1000;
	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);
	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);

	/* A stronger same-epoch candidate appears: we hold, do NOT yield yet. */
	struct remappr_election_offer better = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_USB, 0, true, hi_uid, 1),
	};
	zassert_equal(remappr_election_rx_offer(&e, &better, 150),
		      REMAPPR_ELECT_ACT_NONE, "demotion is delayed, not instant");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_MAIN,
		      "still main during the hold");

	/* Within the delay we keep heartbeating, still main. */
	uint32_t act = remappr_election_tick(&e, 200);
	zassert_false(act & REMAPPR_ELECT_ACT_SEND_HANDOVER);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_MAIN);

	/* At delay expiry: graceful handover with the MANDATORY all-keys-up. */
	act = remappr_election_tick(&e, 1150); /* 150 + 1000 */
	zassert_true(act & REMAPPR_ELECT_ACT_SEND_HANDOVER, "flood MAIN_HANDOVER");
	zassert_true(act & REMAPPR_ELECT_ACT_HID_RELEASE_ALL,
		     "never leave the host with stuck keys");
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_FOLLOWER);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_FOLLOWER);
}

/* A stronger offer to a main with no configured delay yields immediately
 * (un-hysteresed back-compat path). */
ZTEST(election, test_demotion_instant_when_delay_zero)
{
	const uint8_t my_uid[] = {0x09};
	const uint8_t hi_uid[] = {0x01};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_BLE, 0, true, my_uid, 1), 1);
	struct remappr_election e;

	remappr_election_init(&e, &cfg); /* demotion_delay_ms == 0 */
	remappr_election_start(&e, 0);
	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);

	struct remappr_election_offer better = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_USB, 0, true, hi_uid, 1),
	};
	uint32_t act = remappr_election_rx_offer(&e, &better, 150);
	zassert_true(act & REMAPPR_ELECT_ACT_BECOME_FOLLOWER, "instant yield");
	zassert_true(act & REMAPPR_ELECT_ACT_HID_RELEASE_ALL);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_FOLLOWER);
}

/* Migration rate-limit (§6): a second voluntary handover is held off until
 * cfg->handover_min_interval_ms has elapsed since the previous one. */
ZTEST(election, test_voluntary_handover_rate_limited)
{
	const uint8_t my_uid[] = {0x09};
	const uint8_t hi_uid[] = {0x01};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_BLE, 0, true, my_uid, 1), 1);
	struct remappr_election e;

	cfg.demotion_delay_ms = 1000;
	cfg.handover_min_interval_ms = 3000;
	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);
	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);

	struct remappr_election_offer better = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_USB, 0, true, hi_uid, 1),
	};
	/* First handover at 120 + 1000 = 1120. */
	zassert_equal(remappr_election_rx_offer(&e, &better, 120),
		      REMAPPR_ELECT_ACT_NONE);
	zassert_true(remappr_election_tick(&e, 1120) & REMAPPR_ELECT_ACT_SEND_HANDOVER);

	/* No main to follow -> failover re-elects us (no rival offers in this
	 * unit). 3 missed heartbeats (300 ms) then T_elect (100 ms). */
	zassert_true(remappr_election_tick(&e, 1420) & REMAPPR_ELECT_ACT_BROADCAST_OFFER);
	zassert_true(remappr_election_tick(&e, 1520) & REMAPPR_ELECT_ACT_BECOME_MAIN);

	/* A new stronger offer arrives almost immediately. now+delay = 2530, but
	 * the rate limit floors it to last_handover(1120)+3000 = 4120. */
	struct remappr_election_offer better2 = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_USB, 0, true, hi_uid, 1),
	};
	zassert_equal(remappr_election_rx_offer(&e, &better2, 1530),
		      REMAPPR_ELECT_ACT_NONE);
	zassert_false(remappr_election_tick(&e, 2530) & REMAPPR_ELECT_ACT_SEND_HANDOVER,
		      "held by rate limit past the bare delay");
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_MAIN);
	zassert_true(remappr_election_tick(&e, 4120) & REMAPPR_ELECT_ACT_SEND_HANDOVER,
		     "handover fires once the interval elapses");
}

/* D6 BLE HIL F8: a follower with a host link of its own re-offers every
 * challenge_ms in the current epoch; one without (NONE) never does. */
static uint32_t follow_then_tick(uint8_t xport, uint32_t challenge_ms, uint32_t until)
{
	const uint8_t my_uid[] = {0x09};
	const uint8_t main_uid[] = {0x01};
	struct remappr_election_config cfg =
		cfg_make(score(xport, 0, true, my_uid, 1), 2);
	struct remappr_election e;
	uint32_t offers = 0U;

	cfg.challenge_ms = challenge_ms;
	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);
	struct remappr_election_offer main_offer = {
		.epoch = remappr_election_epoch(&e),
		.score = score(REMAPPR_XPORT_USB, 0, true, main_uid, 1),
	};
	(void)remappr_election_rx_offer(&e, &main_offer, 10);
	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_FOLLOWER);

	for (uint32_t t = 150U; t <= until; t += 50U) {
		(void)remappr_election_rx_heartbeat(&e, remappr_election_epoch(&e), t);
		const uint32_t act = remappr_election_tick(&e, t);

		zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_FOLLOWER);
		zassert_false(act & ~REMAPPR_ELECT_ACT_BROADCAST_OFFER, "only offers");
		offers += (act & REMAPPR_ELECT_ACT_BROADCAST_OFFER) ? 1U : 0U;
	}
	return offers;
}

ZTEST(election, test_follower_with_host_link_challenges)
{
	zassert_equal(follow_then_tick(REMAPPR_XPORT_BLE, 2000U, 6000U), 3U,
		      "one offer per challenge_ms (2 s, 4 s, 6 s)");
	zassert_equal(follow_then_tick(REMAPPR_XPORT_NONE, 2000U, 6000U), 0U,
		      "no host link: no challenge");
	zassert_equal(follow_then_tick(REMAPPR_XPORT_BLE, 0U, 6000U), 0U,
		      "challenge_ms 0: off");
}

/* ...and a main without one hands over to that offer after the demotion
 * delay, the same-epoch path: no new epoch, no link drop. */
ZTEST(election, test_main_without_host_link_yields_to_challenger)
{
	const uint8_t my_uid[] = {0x01}; /* the lower UID: it won without the score */
	const uint8_t ch_uid[] = {0x09};
	struct remappr_election_config cfg =
		cfg_make(score(REMAPPR_XPORT_NONE, 0, true, my_uid, 1), 1);
	struct remappr_election e;

	cfg.demotion_delay_ms = 1000;
	remappr_election_init(&e, &cfg);
	remappr_election_start(&e, 0);
	zassert_true(remappr_election_tick(&e, 100) & REMAPPR_ELECT_ACT_BECOME_MAIN);
	const uint16_t epoch = remappr_election_epoch(&e);
	struct remappr_election_offer challenge = {
		.epoch = epoch,
		.score = score(REMAPPR_XPORT_BLE, 0, true, ch_uid, 1),
	};

	zassert_equal(remappr_election_rx_offer(&e, &challenge, 2000),
		      REMAPPR_ELECT_ACT_NONE, "held for the demotion delay");
	const uint32_t act = remappr_election_tick(&e, 3000);

	zassert_true(act & REMAPPR_ELECT_ACT_SEND_HANDOVER);
	zassert_equal(remappr_election_state_get(&e), REMAPPR_ELECT_FOLLOWER);
	zassert_equal(remappr_election_epoch(&e), epoch, "same epoch");
}

ZTEST_SUITE(election, NULL, NULL, NULL, NULL, NULL);
