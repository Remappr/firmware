/*
 * Remappr node-bus — §6 main/coordinator election control-plane.
 *
 * Split from node_bus.c for navigability (see node_bus_internal.h). The single
 * per-node election FSM and its config live in the core TU; this file maps the
 * FSM's broadcast/beacon/handover actions onto flooded CONTROL sends, drives the
 * FSM from received election packets, and ticks the candidacy hysteresis from the
 * service thread. Compiled only when CONFIG_REMAPPR_NODE_BUS_ELECTION is set.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/logging/log.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* ---- election control-plane (§6) ----------------------------------------- */

/* Flood a CONTROL payload out every port (the FSM's broadcast primitive). */
static void nb_flood_control(uint8_t type, const uint8_t *payload, uint16_t len)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_send_control(&nb_ports[i], type, REMAPPR_CTRL_BROADCAST,
				payload, len);
	}
}

static void nb_send_offer(void)
{
	struct remappr_election_offer o = {
		.epoch = remappr_election_epoch(&nb_elect),
		.score = nb_elect_cfg.self,
	};
	uint8_t payload[REMAPPR_ELECTION_OFFER_WIRE_MAX + REMAPPR_ELECT_MAC_LEN];
	int n = remappr_election_offer_encode(&o, payload, sizeof(payload));

	if (n > 0) {
		uint16_t len = (uint16_t)n;

		if (nb_elect_mac_append(REMAPPR_PKT_ELECTION_OFFER, payload, &len,
					sizeof(payload)) == 0) {
			nb_flood_control(REMAPPR_PKT_ELECTION_OFFER, payload, len);
		}
	}
}

/* A BEACON (ROLE_ANNOUNCE) announces the main and serves as the liveness
 * heartbeat; followers refresh their failover timer on each one. */
static void nb_send_beacon(void)
{
	struct remappr_beacon b = {
		.epoch = remappr_election_epoch(&nb_elect),
		.root = nb_elect_cfg.my_node_id,
		.depth = 0,
	};
	uint8_t payload[REMAPPR_BEACON_WIRE + REMAPPR_ELECT_MAC_LEN];
	int n = remappr_beacon_encode(&b, payload, sizeof(payload));

	if (n > 0) {
		uint16_t len = (uint16_t)n;

		if (nb_elect_mac_append(REMAPPR_PKT_ROLE_ANNOUNCE, payload, &len,
					sizeof(payload)) == 0) {
			nb_flood_control(REMAPPR_PKT_ROLE_ANNOUNCE, payload, len);
		}
	}
}

static void nb_send_handover(void)
{
	/* M5.5a carries an empty behavior snapshot; the engine fills active
	 * layers / pending decisions / pressed-key set in M6. The mandatory
	 * all-keys-up is emitted separately via HID_RELEASE_ALL below. */
	struct remappr_main_handover h = {
		.epoch = remappr_election_epoch(&nb_elect),
	};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	int n = remappr_main_handover_encode(&h, payload, sizeof(payload));

	if (n > 0) {
		uint16_t len = (uint16_t)n;

		if (nb_elect_mac_append(REMAPPR_PKT_MAIN_HANDOVER, payload, &len,
					sizeof(payload)) == 0) {
			nb_flood_control(REMAPPR_PKT_MAIN_HANDOVER, payload, len);
		}
	}
}

/* Release every key still held through every port, to the local host (rule 21:
 * a demoting/failing main must never leave the host with stuck keys). */
static void nb_release_all_ports(void)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		nb_synthesize_releases(&nb_ports[i]);
	}
}

static void nb_run_elect_actions(uint32_t act, uint32_t now)
{
	ARG_UNUSED(now);

	if (act == REMAPPR_ELECT_ACT_NONE) {
		return;
	}
	if (act & REMAPPR_ELECT_ACT_BROADCAST_OFFER) {
		nb_send_offer();
	}
	if (act & REMAPPR_ELECT_ACT_BECOME_MAIN) {
		LOG_INF("ELECTED MAIN epoch=%u node=%u",
			remappr_election_epoch(&nb_elect), nb_elect_cfg.my_node_id);
		/* §5 roster: fresh authority — rebuild + flood the snapshot, and
		 * notify the app glue so the live role reaches the radio too. */
		nb_roster_on_become_main();
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* §6 N5b: re-advertise caps — a promoted main with no resolvable
		 * cluster map retracts CAP_POSITION (mode B) so followers don't
		 * forward positions it cannot place. */
		nb_rehello_all();
#endif
	}
	/* FLOOD_BEACON and SEND_HEARTBEAT both map to one beacon flood. */
	if (act & (REMAPPR_ELECT_ACT_FLOOD_BEACON |
		   REMAPPR_ELECT_ACT_SEND_HEARTBEAT)) {
		nb_send_beacon();
	}
	if (act & REMAPPR_ELECT_ACT_SEND_HANDOVER) {
		nb_send_handover();
	}
	if (act & (REMAPPR_ELECT_ACT_HID_RELEASE_ALL |
		   REMAPPR_ELECT_ACT_SYNTHESIZE_RELEASES)) {
		nb_release_all_ports();
	}
	if (act & REMAPPR_ELECT_ACT_BECOME_FOLLOWER) {
		LOG_INF("FOLLOWER epoch=%u node=%u",
			remappr_election_epoch(&nb_elect), nb_elect_cfg.my_node_id);
		nb_roster_on_become_follower();
	}
}

/* Drive the FSM from a received election CONTROL packet. The packet still falls
 * through to the normal flood path so beacons/offers propagate hop-by-hop. */
void nb_handle_election(struct nb_port *p, struct remappr_ctrl_header *h,
		       const uint8_t *payload, uint32_t now)
{
	/* §6 N5b: a node holding a cluster PSK admits an election packet only if its
	 * MAC verifies — an un-MAC'd / forged offer or beacon is never authoritative
	 * (its sender is a default election loser). No PSK => accept as today. */
	const bool mac_ok = nb_elect_mac_ok(h->type, payload, h->len);

	if (h->type == REMAPPR_PKT_ROLE_ANNOUNCE) {
		nb_ckey_on_beacon(p, h->len, mac_ok, now); /* F7 */
	}
	if (!mac_ok) {
		return;
	}
	switch (h->type) {
	case REMAPPR_PKT_ELECTION_OFFER: {
		struct remappr_election_offer o;

		if (remappr_election_offer_decode(payload, h->len, &o) ==
		    REMAPPR_NP_OK) {
			nb_run_elect_actions(
				remappr_election_rx_offer(&nb_elect, &o, now), now);
		}
		break;
	}
	case REMAPPR_PKT_ROLE_ANNOUNCE: {
		struct remappr_beacon b;

		if (remappr_beacon_decode(payload, h->len, &b) == REMAPPR_NP_OK) {
			nb_run_elect_actions(
				remappr_election_rx_beacon(&nb_elect, &b, now), now);
		}
		break;
	}
	case REMAPPR_PKT_MAIN_HANDOVER: {
		struct remappr_main_handover ho;

		if (remappr_main_handover_decode(payload, h->len, &ho) ==
		    REMAPPR_NP_OK) {
			/* Successor reseed: accept + log; behavior-state apply (active
			 * layers / pending decisions / pressed set) is M6. */
			LOG_INF("rx MAIN_HANDOVER epoch=%u layers=0x%08x pressed=%u",
				ho.epoch, ho.active_layers, ho.pressed_count);
		}
		break;
	}
	default:
		break;
	}
}

/* Drive the per-node election each tick: track link presence for the candidacy
 * hysteresis, kick off the campaign once stable, and advance the FSM clock
 * (T_elect, beacon/heartbeat, failover). */
void nb_service_election(uint32_t now)
{
	bool present = false;

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (nb_detect_level(&nb_ports[i])) {
			present = true;
			break;
		}
	}

	if (present && !nb_elect_link_seen) {
		remappr_election_link_up(&nb_elect, now);
		nb_elect_link_seen = true;
	} else if (!present && nb_elect_link_seen) {
		remappr_election_link_down(&nb_elect, now);
		nb_elect_link_seen = false;
	}

	nb_elect_refresh_class();
	if (nb_ckey_hold_election(now)) {
		(void)remappr_election_rx_heartbeat(&nb_elect,
						    remappr_election_epoch(&nb_elect), now);
	}
	if (remappr_election_state_get(&nb_elect) == REMAPPR_ELECT_IDLE &&
	    remappr_election_can_campaign(&nb_elect, now)) {
		nb_run_elect_actions(remappr_election_start(&nb_elect, now), now);
	}

	nb_run_elect_actions(remappr_election_tick(&nb_elect, now), now);
}
