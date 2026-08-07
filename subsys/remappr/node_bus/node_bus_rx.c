/*
 * Remappr node-bus — ingress packet pipeline.
 *
 * Split from node_bus.c for navigability (see node_bus_internal.h). This is the
 * receive side: input-event forwarding (consume on the main, queue upstream
 * otherwise), the §12 multi-hop short-id routing (ROUTE_UPDATE request/grant),
 * the per-direction CONTROL dispatch (join handshake, §23 time-sync, §19 config
 * advertise/serve, §7 downstream verbs and the generic flood/forward verdict),
 * and the COBS deframer that feeds them. Shared state and helpers live in the
 * core TU and are reached via node_bus_internal.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/ring_buffer.h>

#include <remappr/node_route.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* §N4b-2: parse the optional {role, term, flags} status tail a peer appends to
 * its HEARTBEAT after the config-ident base. Gated on the sender's ROLE_STATUS
 * cap (recorded from its HELLO), never on length alone — a config-sync base is
 * already 8 bytes and must not be mistaken for a tail. Logs on first sight and
 * on change and records the peer's role for a cluster-diagnostics reader
 * (N4b-3). A peer without the cap omits the tail, so this is a no-op for it. */
static void nb_rx_peer_status(struct nb_port *p, const uint8_t *payload,
			      uint16_t len)
{
	if (!(p->peer_caps & REMAPPR_NODE_CAP_ROLE_STATUS) ||
	    len < NB_HB_BASE_LEN + REMAPPR_NODE_HB_STATUS_TAIL_LEN) {
		return;
	}

	uint8_t role = payload[NB_HB_BASE_LEN];
	uint16_t term = (uint16_t)payload[NB_HB_BASE_LEN + 1U] |
			((uint16_t)payload[NB_HB_BASE_LEN + 2U] << 8);
	uint8_t flags = payload[NB_HB_BASE_LEN + 3U];

	if (!p->peer_status_seen || p->peer_role != role ||
	    p->peer_term != term || p->peer_flags != flags) {
		LOG_INF("%s: peer role=%s term=%u%s", p->name,
			role ? "coordinator" : "follower", term,
			(flags & REMAPPR_NODE_HB_FLAG_BUSY) ? " BUSY" : "");
	}
	p->peer_role = role;
	p->peer_term = term;
	p->peer_flags = flags;
	p->peer_status_seen = true;
}

/* ---- received-packet handling -------------------------------------------- */

static void nb_handle_input(struct nb_port *p, const struct remappr_input_event *ev)
{
	enum remappr_fwd fwd = remappr_forward_input(nb_role_is_main());

	if (fwd == REMAPPR_FWD_CONSUME) {
		nb_track_press(p, ev);
		nb_deliver(ev);
	} else if (fwd == REMAPPR_FWD_FORWARD && nb_upstream >= 0) {
		uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
		int n = remappr_input_event_frame(ev, frame, sizeof(frame));

		if (n > 0) {
			nb_enqueue(&nb_ports[nb_upstream], frame, (uint16_t)n,
				   REMAPPR_TX_INPUT);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
			nb_fwd_track(ev); /* §5.2: a relayed key joins our snapshot */
#endif
		}
	}
}

/* ---- multi-hop short-ID allocation (§12) --------------------------------- */

/* Send a ROUTE_UPDATE on @p out. dst is unused (routing is explicit in
 * nb_handle_route), so it is broadcast. */
static void nb_send_route(struct nb_port *out, const struct remappr_route_update *r)
{
	uint8_t payload[REMAPPR_ROUTE_WIRE_MAX];
	int n = remappr_route_encode(r, payload, sizeof(payload));

	if (n > 0) {
		nb_send_control(out, REMAPPR_PKT_ROUTE_UPDATE, REMAPPR_CTRL_BROADCAST,
				payload, (uint16_t)n);
	}
}

/* A relay defers a downstream child's join until the main grants a short-id:
 * stash the HELLO and ask upstream. @p p is the child-facing downstream port;
 * the request's nonce is that port's index so the grant can be matched back. */
static void nb_route_request_id(struct nb_port *p, const struct remappr_hello *hello)
{
	if (p->awaiting_id || nb_upstream < 0) {
		return; /* already pending, or no parent to ask */
	}
	p->pending_hello = *hello;
	p->awaiting_id = true;

	struct remappr_route_update req = {
		.kind = REMAPPR_ROUTE_REQUEST,
		.origin_node_id = NB_MY_NODE_ID,
		.nonce = (uint8_t)(p - nb_ports),
	};
	LOG_INF("%s: requesting short-id for child (nonce %u)", p->name, req.nonce);
	nb_send_route(&nb_ports[nb_upstream], &req);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c: pass a relayed node's identity toward the main. Emitted by the relay that
 * admitted it (once, at the grant) and re-emitted by each further relay on the way
 * up — like a ROUTE_REQUEST, it travels hop-by-hop rather than through the generic
 * §11 forwarding, so it never floods back down the tree. A node with no upstream
 * (the main itself) sends nothing. */
static void nb_send_node_desc(uint16_t short_id, const struct remappr_hello *hello)
{
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	struct remappr_node_desc d = {
		.short_id = short_id,
		.hello = *hello,
	};
	int n;

	if (nb_upstream < 0 || !(hello->caps & REMAPPR_NODE_CAP_POSITION)) {
		/* No parent to tell, or a mode-B node the main never resolves by
		 * identity — stay silent and keep the link as quiet as before. */
		return;
	}
	n = remappr_node_desc_encode(&d, payload, sizeof(payload));
	if (n > 0) {
		LOG_DBG("relaying descriptor for short-id %u upstream", short_id);
		nb_send_control(&nb_ports[nb_upstream], REMAPPR_PKT_NODE_DESCRIPTOR,
				REMAPPR_CTRL_BROADCAST, payload, (uint16_t)n);
	}
}

/* A NODE_DESCRIPTOR arriving from below: the main LEARNS the node (its events can
 * now resolve to a cluster node), any other relay passes it further up. Consumes
 * the frame either way. */
static void nb_handle_node_desc(const uint8_t *payload, uint16_t len)
{
	struct remappr_node_desc d;

	if (remappr_node_desc_decode(payload, len, &d) != REMAPPR_NP_OK ||
	    d.short_id == 0U || d.short_id > UINT8_MAX) {
		return; /* malformed, or an id outside the 1-byte source space */
	}
	if (nb_role_is_main()) {
		LOG_INF("main: learned relayed node short-id %u (%s geometry)",
			d.short_id, d.hello.has_geometry ? "with" : "no");
		nb_cluster_src_learn((uint8_t)d.short_id, &d.hello);
	} else {
		nb_send_node_desc(d.short_id, &d.hello);
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

/* Handle a ROUTE_UPDATE (runs regardless of port direction; consumes the frame).
 * REQUEST flows up to the main, which allocates and floods a GRANT back down;
 * the requesting relay matches the grant by origin + nonce and resumes the join. */
static void nb_handle_route(struct nb_port *p, const uint8_t *payload,
			    uint16_t len, uint32_t now)
{
	struct remappr_route_update r;

	if (remappr_route_decode(payload, len, &r) != REMAPPR_NP_OK) {
		return;
	}

	if (r.kind == REMAPPR_ROUTE_REQUEST) {
		if (nb_role_is_main()) {
			struct remappr_route_update g = {
				.kind = REMAPPR_ROUTE_GRANT,
				.origin_node_id = r.origin_node_id,
				.nonce = r.nonce,
				.short_id = nb_alloc_short_id(),
			};
			LOG_INF("main: granting short-id %u to node %u (nonce %u)",
				g.short_id, g.origin_node_id, g.nonce);
			for (int i = 0; i < NB_PORT_COUNT; i++) {
				if (nb_ports[i].dir == NB_DOWNSTREAM) {
					nb_send_route(&nb_ports[i], &g);
				}
			}
			/* §5 roster: a freshly minted member joins the cluster
			 * view and the new snapshot floods with the grant. */
			nb_roster_on_member(g.short_id);
		} else if (nb_upstream >= 0) {
			nb_send_route(&nb_ports[nb_upstream], &r); /* relay up */
		}
		return;
	}

	/* GRANT. */
	if (r.origin_node_id == NB_MY_NODE_ID) {
		if (r.nonce < NB_PORT_COUNT) {
			struct nb_port *cp = &nb_ports[r.nonce];

			if (cp->awaiting_id) {
				cp->join_cfg.assign_short_id = r.short_id;
				cp->awaiting_id = false;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
				/* §N4c: the main minted this id but never saw whose
				 * it is — the child's HELLO stopped here. Re-state it
				 * upstream so a mode-A main can map this node's events
				 * (and place it from the geometry it declared). */
				nb_send_node_desc(r.short_id, &cp->pending_hello);
#endif
				nb_run_actions(cp, remappr_join_hello(&cp->join,
						&cp->pending_hello, now), now);
			}
		}
		return;
	}

	/* Not ours — flood it on, away from the ingress port. */
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (&nb_ports[i] != p) {
			nb_send_route(&nb_ports[i], &r);
		}
	}
}

static void nb_handle_control(struct nb_port *p, struct remappr_ctrl_header *h,
			      const uint8_t *payload, uint32_t now)
{
	LOG_DBG("%s: rx CONTROL type=0x%02x len=%u src=%u state=%d", p->name,
		h->type, h->len, h->src, p->join.state);

	if (h->type == REMAPPR_PKT_ROUTE_UPDATE) {
		nb_handle_route(p, payload, h->len, now);
		return;
	}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c: a relayed node's identity, travelling up like a ROUTE_REQUEST. */
	if (h->type == REMAPPR_PKT_NODE_DESCRIPTOR) {
		if (p->dir == NB_DOWNSTREAM) {
			nb_handle_node_desc(payload, h->len);
		}
		return; /* never travels back down the tree */
	}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
	/* Drive the election FSM on election packets, then let them flood on
	 * (handled below) so beacons/offers reach the rest of the tree. */
	if (h->type == REMAPPR_PKT_ELECTION_OFFER ||
	    h->type == REMAPPR_PKT_ROLE_ANNOUNCE ||
	    h->type == REMAPPR_PKT_MAIN_HANDOVER) {
		nb_handle_election(h, payload, now);
	}
#endif

	/* Role is per-PORT, not per-node: a downstream port faces children, so it
	 * runs the parent side of the join (assign short-id, serve time-sync +
	 * config); an upstream port faces the parent, so it runs the child side.
	 * The cluster main has no live upstream; a relay runs both — parent on its
	 * downstream link, child on its upstream link (multi-hop join, §12). */
	if (p->dir == NB_DOWNSTREAM) {
		switch (h->type) {
		case REMAPPR_PKT_HELLO: {
			struct remappr_hello remote;

			if (remappr_hello_decode(payload, h->len, &remote) !=
			    REMAPPR_NP_OK) {
				return;
			}
			p->peer_caps = remote.caps; /* §N4b-2: gate the HB tail */
			/* Short-IDs are minted by the main so they are globally
			 * unique (§12). The main allocates one now; a relay defers
			 * the join and asks the main for an id first. */
			if (nb_role_is_main()) {
				p->join_cfg.assign_short_id = nb_alloc_short_id();
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
				/* §N4c mode-A: a follower advertising CAP_POSITION
				 * forwards raw positions; cache its short-id -> UID so
				 * the RX resolve path maps its events to a cluster node.
				 * Direct children only — a relayed descendant's UID does
				 * not reach the main (its join goes via ROUTE_UPDATE). */
				if (remote.caps & REMAPPR_NODE_CAP_POSITION) {
					nb_cluster_src_learn(
						(uint8_t)p->join_cfg.assign_short_id,
						&remote);
				}
#endif
				nb_run_actions(p, remappr_join_hello(&p->join,
						&remote, now), now);
			} else {
				nb_route_request_id(p, &remote);
			}
			return;
		}
		case REMAPPR_PKT_TIME_SYNC: {
			/* §23: answer the child's SYNC_REQ with a stamped SYNC_RESP.
			 * t2 is the receive stamp; t3 is taken inside nb_send_sync_resp
			 * just before transmit. Sending the RESP completes our part of
			 * the exchange, so advance the join FSM. */
			struct remappr_sync_req req;

			if (h->len != REMAPPR_SYNC_REQ_WIRE ||
			    remappr_sync_req_decode(payload, h->len, &req) !=
			    REMAPPR_NP_OK) {
				return; /* not a REQ (e.g. a stray RESP) — ignore */
			}
			nb_send_sync_resp(p, req.t1, nb_ts_now());
			nb_run_actions(p, remappr_join_time_synced(&p->join, now),
				       now);
			return;
		}
		case REMAPPR_PKT_HEARTBEAT:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			/* §19: the child advertises its config (version, crc32). Its
			 * crc is the join compare key. While the child is pulling
			 * (state CONFIG_SYNC) a matching crc means it has caught up. */
			if (h->len >= 8) {
				uint32_t child_crc = (uint32_t)payload[4] |
						     ((uint32_t)payload[5] << 8) |
						     ((uint32_t)payload[6] << 16) |
						     ((uint32_t)payload[7] << 24);

				if (p->join.state == REMAPPR_JOIN_CONFIG_CHECK) {
					nb_run_actions(p, remappr_join_config_hash(
						&p->join, child_crc, now), now);
				} else if (p->join.state == REMAPPR_JOIN_CONFIG_SYNC &&
					   child_crc == nb_cfg_crc) {
					nb_run_actions(p, remappr_join_config_synced(
						&p->join, now), now);
				}
			}
#else
			if (p->join.state == REMAPPR_JOIN_CONFIG_CHECK &&
			    h->len >= 4) {
				uint32_t hash = (uint32_t)payload[0] |
						((uint32_t)payload[1] << 8) |
						((uint32_t)payload[2] << 16) |
						((uint32_t)payload[3] << 24);
				nb_run_actions(p, remappr_join_config_hash(
						&p->join, hash, now), now);
			}
#endif
			nb_rx_peer_status(p, payload, h->len); /* §N4b-2 */
			return;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
		case REMAPPR_PKT_CONFIG_SYNC:
			/* Source side: answer a child's pull REQ (10-byte payload). */
			if (h->len == REMAPPR_CFGSYNC_REQ_WIRE) {
				nb_cfg_serve_req(p, payload, h->len);
			}
			return;
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH)
		case REMAPPR_PKT_STATE_SNAPSHOT:
			/* §5.2: a child re-advertised its forwarded held-key set. The
			 * coordinator reconciles it against this port's tracker; a relay
			 * ignores it (its own upstream snapshot re-represents this
			 * subtree). Consumed either way — snapshots do not flood. */
			nb_reconcile_snapshot(p, payload, h->len);
			return;
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
		case REMAPPR_PKT_BAUD_SWITCH_REQ:
			nb_baud_on_req(p, payload, h->len);
			return;
		case REMAPPR_PKT_BAUD_SWITCH_ACK:
			nb_baud_on_ack(p, payload, h->len);
			return;
#endif
		default:
			break;
		}
	} else { /* child side */
		switch (h->type) {
		case REMAPPR_PKT_HELLO: {
			struct remappr_hello remote;

			if (remappr_hello_decode(payload, h->len, &remote) !=
			    REMAPPR_NP_OK) {
				return;
			}
			p->peer_caps = remote.caps; /* §N4b-2: gate the HB tail */
			if (remappr_proto_negotiate(REMAPPR_NODE_PROTO_VERSION,
						    REMAPPR_NODE_PROTO_VERSION,
						    remote.proto_min,
						    remote.proto_max) < 0) {
				LOG_ERR("%s: no common version with main (§36)",
					p->name);
				return;
			}
			nb_send_hello(p); /* reply with ours */
			p->child = NB_CHILD_HELLO_SENT;
			return;
		}
		case REMAPPR_PKT_NODE_INFO:
			if (h->len >= 2) {
				p->my_short_id = (uint16_t)payload[0] |
						 ((uint16_t)payload[1] << 8);
				p->child = NB_CHILD_ASSIGNED;
				LOG_INF("%s: assigned short-id %u", p->name,
					p->my_short_id);
				/* §23: kick off the two-way time-sync exchange. */
				nb_send_sync_req(p);
			}
			return;
		case REMAPPR_PKT_TIME_SYNC: {
			/* §23: a SYNC_RESP for our outstanding SYNC_REQ. Stamp t4,
			 * fold the offset/delay sample, and chain to the parent's
			 * root offset. Completing this marks us operational. */
			struct remappr_sync_resp resp;
			struct remappr_sync_sample sample;
			uint32_t t4 = nb_ts_now();

			if (h->len != REMAPPR_SYNC_RESP_WIRE || !p->sync_pending ||
			    remappr_sync_resp_decode(payload, h->len, &resp) !=
			    REMAPPR_NP_OK || resp.t1 != p->sync_t1) {
				return; /* not our RESP — ignore (stale/duplicate) */
			}
			p->sync_pending = false;
			if (remappr_timesync_compute(resp.t1, resp.t2, resp.t3, t4,
						     &sample) == REMAPPR_NP_OK &&
			    !remappr_timesync_update(&p->ts, &sample,
						     resp.parent_root_offset)) {
				/* §5.2 gate dropped this sample (bad or burst-skewed
				 * delay); the estimate is unchanged, liveness already
				 * refreshed in nb_process_frame. */
				LOG_DBG("%s: timesync sample gated (delay %d us)",
					p->name, sample.delay_us);
			}
			if (p->child >= NB_CHILD_ASSIGNED) {
				p->child = NB_CHILD_READY;
				p->ready = true;
				LOG_INF("%s: child READY (offset %d us, root %d us)",
					p->name, p->ts.offset_to_parent,
					p->ts.root_offset);
			}
			return;
		}
		case REMAPPR_PKT_HEARTBEAT:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			/* §19: the parent advertises its config (version, crc32). If
			 * we are behind, pull it. */
			if (h->len >= 8 && p->child >= NB_CHILD_ASSIGNED) {
				uint32_t pv = (uint32_t)payload[0] |
					      ((uint32_t)payload[1] << 8) |
					      ((uint32_t)payload[2] << 16) |
					      ((uint32_t)payload[3] << 24);
				uint32_t pc = (uint32_t)payload[4] |
					      ((uint32_t)payload[5] << 8) |
					      ((uint32_t)payload[6] << 16) |
					      ((uint32_t)payload[7] << 24);

				nb_cfg_on_parent_ident(p, pv, pc);
			}
#endif
			nb_rx_peer_status(p, payload, h->len); /* §N4b-2 */
			return; /* liveness only — last_rx already refreshed */
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
		case REMAPPR_PKT_CONFIG_SYNC:
			/* Puller side: a CHUNK (18+-byte payload) of the parent's blob. */
			if (h->len >= REMAPPR_CFGSYNC_CHUNK_WIRE_MIN) {
				nb_cfg_on_chunk(p, payload, h->len);
			}
			return;
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_BAUD_SWITCH)
		case REMAPPR_PKT_BAUD_SWITCH_REQ:
			nb_baud_on_req(p, payload, h->len);
			return;
		case REMAPPR_PKT_BAUD_SWITCH_ACK:
			nb_baud_on_ack(p, payload, h->len);
			return;
#endif
		default:
			break;
		}
	}

	/* Not consumed above: apply the generic forwarding verdict (§11). */
	enum remappr_fwd fwd = remappr_forward_control(h, NB_MY_NODE_ID);

	/* §7 downstream plane: a verb addressed to us (CONSUME) or broadcast
	 * (FLOOD) is applied locally via the control sink. A FLOOD still floods on
	 * below so the rest of the subtree applies it too. */
	if (fwd == REMAPPR_FWD_CONSUME || fwd == REMAPPR_FWD_FLOOD) {
		nb_dispatch_control(h, h->len ? payload : NULL);
	}

	if (fwd == REMAPPR_FWD_FORWARD || fwd == REMAPPR_FWD_FLOOD) {
		uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
		int n = remappr_ctrl_frame(h, h->len ? payload : NULL,
					   frame, sizeof(frame));

		if (n > 0) {
			for (int i = 0; i < NB_PORT_COUNT; i++) {
				struct nb_port *q = &nb_ports[i];

				if (q == p) {
					continue; /* never echo to ingress */
				}
				if (fwd == REMAPPR_FWD_FORWARD &&
				    q->dir != NB_UPSTREAM) {
					continue; /* unicast: toward parent */
				}
				nb_enqueue(q, frame, (uint16_t)n,
					   REMAPPR_TX_CONTROL);
			}
		}
	}
}

static void nb_process_frame(struct nb_port *p, const uint8_t *frame, size_t len,
			     uint32_t now)
{
	uint8_t dec[REMAPPR_CTRL_RECORD_MAX];
	int dl = remappr_cobs_decode(frame, len, dec, sizeof(dec));

	if (dl < 0) {
		LOG_DBG("%s: bad COBS frame (%d)", p->name, dl);
		return;
	}

	p->last_rx_ms = now;

	if (dl == REMAPPR_INPUT_EVENT_LEN + 1) {
		/* Fast path: already decoded — verify CRC-8 and decode in place. */
		struct remappr_input_event ev;

		if (remappr_crc8_ccitt(dec, REMAPPR_INPUT_EVENT_LEN) !=
		    dec[REMAPPR_INPUT_EVENT_LEN]) {
			LOG_DBG("%s: input CRC fail", p->name);
			return;
		}
		if (remappr_input_event_decode(dec, &ev) == REMAPPR_NP_OK) {
			nb_handle_input(p, &ev);
		}
	} else {
		struct remappr_ctrl_header h;
		const uint8_t *payload;
		uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];

		if (remappr_ctrl_deframe(frame, len, scratch, sizeof(scratch),
					 &h, &payload) == REMAPPR_NP_OK) {
			nb_handle_control(p, &h, payload, now);
		} else {
			LOG_DBG("%s: control deframe fail", p->name);
		}
	}
}

void nb_drain_rx(struct nb_port *p, uint32_t now)
{
	uint8_t b;

	while (ring_buf_get(&p->rx_rb, &b, 1) == 1) {
		if (b == REMAPPR_FRAME_DELIMITER) {
			if (p->rx_len > 0 && !p->rx_ovf) {
				nb_process_frame(p, p->rx_acc, p->rx_len, now);
			}
			p->rx_len = 0;
			p->rx_ovf = false;
		} else if (p->rx_len < sizeof(p->rx_acc)) {
			p->rx_acc[p->rx_len++] = b;
		} else {
			p->rx_ovf = true; /* oversize — drop to next delimiter */
		}
	}
}