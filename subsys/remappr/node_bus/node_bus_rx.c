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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/ring_buffer.h>

#include <remappr/node_route.h>

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
#include <remappr/app_loop.h>
#endif
#endif

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* Length of the config-ident base a peer put at the front of its HEARTBEAT: 8
 * (version + crc32, a config-sync peer), 4 (bare hash) or 0 (too short). Read
 * from the frame, not from this node's build, so a cluster mixing config-sync
 * and plain builds still finds each peer's status tail: a ROLE_STATUS peer
 * appends exactly REMAPPR_NODE_HB_STATUS_TAIL_LEN bytes after its base. */
static uint16_t nb_hb_base_len(const struct nb_port *p, uint16_t len)
{
	uint32_t tail = 0U;

	if (p->peer_caps & REMAPPR_NODE_CAP_ROLE_STATUS) {
		tail = REMAPPR_NODE_HB_STATUS_TAIL_LEN +
		       ((p->peer_caps & REMAPPR_NODE_CAP_POWER_LEVEL) ? REMAPPR_NODE_HB_POWER_LEN : 0U);
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
		tail += (p->peer_caps & REMAPPR_NODE_CAP_SIDE_STATUS) ? REMAPPR_NODE_HB_SIDE_LEN : 0U;
#endif
	}
	return (len >= tail + 8U) ? 8U : ((len >= tail + 4U) ? 4U : 0U);
}

/* §N4b-2: parse the optional {role, term, flags} status tail a peer appends to
 * its HEARTBEAT after the config-ident base. Gated on the sender's ROLE_STATUS
 * cap (recorded from its HELLO), never on length alone — a config-sync base is
 * already 8 bytes and must not be mistaken for a tail. Logs on first sight and
 * on change and records the peer's role for a cluster-diagnostics reader
 * (N4b-3). A peer without the cap omits the tail, so this is a no-op for it. */
static void nb_rx_peer_status(struct nb_port *p, const uint8_t *payload,
			      uint16_t len)
{
	uint16_t base = nb_hb_base_len(p, len);

	if (!(p->peer_caps & REMAPPR_NODE_CAP_ROLE_STATUS) || base == 0U ||
	    len < base + REMAPPR_NODE_HB_STATUS_TAIL_LEN) {
		return;
	}

	payload += base;
	len -= base;

	uint8_t role = payload[0];
	uint16_t term = (uint16_t)payload[1] | ((uint16_t)payload[2] << 8);
	uint8_t flags = payload[3];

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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	nb_fnr_on_heartbeat(p, flags);
#endif
	/* §5.8 the power byte, then §5.2 the side tail, each only by its cap. */
	uint16_t at = REMAPPR_NODE_HB_STATUS_TAIL_LEN;

	if (p->peer_caps & REMAPPR_NODE_CAP_POWER_LEVEL) {
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_POWER)
		if (len >= at + REMAPPR_NODE_HB_POWER_LEN) {
			nb_power_rx(p, payload[at]);
		}
#endif
		at += REMAPPR_NODE_HB_POWER_LEN;
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	if ((p->peer_caps & REMAPPR_NODE_CAP_SIDE_STATUS) &&
	    len >= at + REMAPPR_NODE_HB_SIDE_LEN) {
		remappr_cluster_on_peer_side((uint8_t)(p - nb_ports), &payload[at], role != 0U);
	}
#endif
}

/* ---- received-packet handling -------------------------------------------- */

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
#define NB_INPUT_LINKAGE /* node_bus_esb.c feeds the member's radio input here */
#else
#define NB_INPUT_LINKAGE static
#endif

NB_INPUT_LINKAGE void nb_handle_input(struct nb_port *p, const struct remappr_input_event *ev)
{
	enum remappr_fwd fwd = remappr_forward_input(nb_role_is_main());

	/* A child earns its source id at ASSIGN; before that (or once its port has
	 * departed) its frames carry no id we granted, so they are not ours to act on. */
	if (p->dir == NB_DOWNSTREAM &&
	    !(p->join.state >= REMAPPR_JOIN_TIME_SYNC &&
	      p->join.state <= REMAPPR_JOIN_READY)) {
		LOG_DBG("%s: input from an unjoined port dropped", p->name);
		return;
	}
	nb_power_input(); /* §5.8: a member's input is cluster activity */

	if (fwd == REMAPPR_FWD_CONSUME) {
		if (nb_track_press(p, ev)) {
			nb_deliver(ev);
		}
	} else if (fwd == REMAPPR_FWD_FORWARD && nb_upstream >= 0) {
		/* A relay tracks what it forwards per ingress port too, so a departing
		 * subtree's held keys are released upstream (rule 21 across hops). */
		if (nb_track_press(p, ev)) {
			(void)nb_forward_upstream(ev); /* §5.2: also joins our snapshot */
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
	p->awaiting_since = k_uptime_get_32();

	struct remappr_route_update req = {
		.kind = REMAPPR_ROUTE_REQUEST,
		.origin_node_id = NB_MY_NODE_ID,
		.nonce = (uint8_t)(p - nb_ports),
	};
	LOG_INF("%s: requesting short-id for child (nonce %u)", p->name, req.nonce);
	nb_send_route(&nb_ports[nb_upstream], &req);
}

void nb_route_release(uint8_t nonce, uint16_t short_id)
{
	struct remappr_route_update rel = {
		.kind = REMAPPR_ROUTE_RELEASE,
		.origin_node_id = NB_MY_NODE_ID,
		.nonce = nonce,
		.short_id = short_id,
	};

	if (nb_upstream < 0 || short_id == 0U) {
		return;
	}
	LOG_DBG("releasing short-id %u (port %u) upstream", short_id, nonce);
	nb_send_route(&nb_ports[nb_upstream], &rel);
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* §N4c: pass a relayed node's identity toward the main. Emitted by the relay that
 * admitted it (once, at the grant) and re-emitted by each further relay on the way
 * up — like a ROUTE_REQUEST, it travels hop-by-hop rather than through the generic
 * §11 forwarding, so it never floods back down the tree. A node with no upstream
 * (the main itself) sends nothing. */
static void nb_send_node_desc(uint16_t short_id, const struct remappr_hello *hello)
{
	uint8_t payload[REMAPPR_NODE_DESC_WIRE_MAX];
	struct remappr_node_desc d = {
		.short_id = short_id,
		.hello = *hello,
	};
	int n;

	/* No parent to tell, or (without the cluster runtime, which lists every
	 * member) a mode-B node the main never resolves by identity: stay silent
	 * and keep the link as quiet as before. */
	if (nb_upstream < 0 ||
	    (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER) && !(hello->caps & REMAPPR_NODE_CAP_POSITION))) {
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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		if (d.hello.caps & REMAPPR_NODE_CAP_POSITION) {
			nb_cluster_src_learn((uint8_t)d.short_id, &d.hello);
		}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
		remappr_cluster_on_member(d.short_id, &d.hello); /* GET_MEMBERS */
#endif
	} else {
		nb_send_node_desc(d.short_id, &d.hello);
	}
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD || CONFIG_REMAPPR_CLUSTER */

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

	if (r.kind == REMAPPR_ROUTE_RELEASE) {
		/* A relay's child departed (or a grant went stale): the main takes
		 * the id back — only from the port it was minted through. */
		if (nb_role_is_main()) {
			LOG_INF("main: short-id %u released by node %u", r.short_id,
				r.origin_node_id);
			nb_release_short_id(p, r.short_id);
		} else if (nb_upstream >= 0) {
			nb_send_route(&nb_ports[nb_upstream], &r); /* relay up */
		}
		return;
	}

	if (r.kind == REMAPPR_ROUTE_REQUEST) {
		if (nb_role_is_main()) {
			struct remappr_route_update g = {
				.kind = REMAPPR_ROUTE_GRANT,
				.origin_node_id = r.origin_node_id,
				.nonce = r.nonce,
				/* Owned by the ingress port: the requester's subtree. */
				.short_id = nb_alloc_short_id(p),
			};

			if (g.short_id == 0U) {
				LOG_ERR("main: short-id space exhausted — node %u not "
					"admitted", r.origin_node_id);
				return;
			}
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
		struct nb_port *cp = (r.nonce < NB_PORT_COUNT) ? &nb_ports[r.nonce] : NULL;
		uint32_t act = REMAPPR_JOIN_ACT_NONE;

		if (cp != NULL && cp->awaiting_id) {
			cp->join_cfg.assign_short_id = r.short_id;
			cp->awaiting_id = false;
			act = remappr_join_hello(&cp->join, &cp->pending_hello, now);
		}
		if (!(act & REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID)) {
			/* Nobody to give it to (the child left, the request was
			 * abandoned, or the child is incompatible): hand it back. */
			nb_route_release(r.nonce, r.short_id);
			if (cp != NULL) {
				nb_run_actions(cp, act, now);
			}
			return;
		}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
		/* §N4c: the main minted this id but never saw whose it is — the
		 * child's HELLO stopped here. Re-state it upstream so a mode-A main
		 * can map this node's events (and place it from the geometry it
		 * declared). */
		nb_send_node_desc(r.short_id, &cp->pending_hello);
#endif
		nb_run_actions(cp, act, now);
		return;
	}

	/* Not ours — flood it on, away from the ingress port. */
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		if (&nb_ports[i] != p) {
			nb_send_route(&nb_ports[i], &r);
		}
	}
}

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* §5.1: a neighbour's HELLO names its cluster id. Take it when it outranks
 * ours (a coordinator's equal-rank id arrives with ROSTER_SYNC instead); a main
 * that adopts floods the new id to the rest of the cluster.
 * shortcut: only direct neighbours are heard; a relayed member's id reaches the
 * main only once NODE_DESCRIPTOR is sent for every node, not just mode-A ones. */
static void nb_cluster_on_hello(const struct remappr_hello *remote)
{
	const struct remappr_cluster_id peer = {
		.id = remote->cluster_id,
		.source = remote->id_source,
	};

	if (!remote->has_cluster) {
		return;
	}
	/* A main floods when it adopted, or when the member's id differs from its
	 * own (the member cleared or lost it): the snapshot carries the id. */
	if (remappr_cluster_on_peer_id(&peer, false) ||
	    remote->cluster_id != remappr_cluster_id_get()) {
		if (nb_role_is_main()) {
			nb_roster_publish();
		}
	}
}
#else
static inline void nb_cluster_on_hello(const struct remappr_hello *remote)
{
	ARG_UNUSED(remote);
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
/* §5.2 (D7): a joined child re-HELLOs when its side settles late (inferred) or
 * moves (a conflict). The coordinator refreshes its member record and, when the
 * side changed, drops the child's cached identity: the departure observer
 * releases its placed range, so its next key places it again by side. */
static void nb_rehello_refresh(struct nb_port *p, const struct remappr_hello *remote)
{
	const uint16_t sid = p->join_cfg.assign_short_id; /* the id the main minted */
	const uint8_t side = remote->has_side ? remote->side : REMAPPR_SIDE_NONE;

	if (!nb_role_is_main() || p->join.state != REMAPPR_JOIN_READY || sid == 0U ||
	    side == remappr_cluster_member_side(sid)) {
		return;
	}
	remappr_cluster_on_member(sid, remote);
#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
	if (nb_peer_link(p) != 0U) {
		remappr_cluster_member_on_peer(sid, nb_peer_link(p)); /* as at the join */
	}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	nb_cluster_src_forget((uint8_t)sid);
	if (remote->caps & REMAPPR_NODE_CAP_POSITION) {
		nb_cluster_src_learn((uint8_t)sid, remote);
	}
#endif
	LOG_INF("%s: member %u now side %u", p->name, sid, side);
}
#else
static inline void nb_rehello_refresh(struct nb_port *p, const struct remappr_hello *remote)
{
	ARG_UNUSED(p);
	ARG_UNUSED(remote);
}
#endif

static void nb_handle_control(struct nb_port *p, struct remappr_ctrl_header *h,
			      const uint8_t *payload, uint32_t now)
{
	LOG_DBG("%s: rx CONTROL type=0x%02x len=%u src=%u state=%d", p->name,
		h->type, h->len, h->src, p->join.state);

#if NB_FORGET
	if (p->removed) {
		if ((uint32_t)(now - p->removed_ms) < NB_REMOVED_DEAF_MS) {
			return;
		}
		p->removed = false;
	}
#endif
	if (h->type == REMAPPR_PKT_ROUTE_UPDATE) {
		nb_handle_route(p, payload, h->len, now);
		return;
	}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) || IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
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
		nb_handle_election(p, h, payload, now);
	}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_XFER)
	/* F7: either end of a wire asks, whatever the port's direction. Never forwarded. */
	if (h->type == REMAPPR_PKT_CLUSTER_KEY_REQ) {
		nb_ckey_on_req(p, payload, h->len);
		return;
	}
	if (h->type == REMAPPR_PKT_CLUSTER_KEY_SEALED) {
		nb_ckey_on_sealed(p, payload, h->len);
		return;
	}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	if (h->type == REMAPPR_PKT_FN_REPORT) {
		nb_fnr_on_report(p, h, payload);
		return;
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
			nb_cluster_on_hello(&remote);
			/* Only the HELLO that answers ours starts a join. A child sends
			 * several (its own probes, a reply to each of ours, a re-HELLO
			 * after a caps change); the rest just refresh its caps above. */
			if (p->join.state != REMAPPR_JOIN_HELLO_WAIT || p->awaiting_id) {
				nb_rehello_refresh(p, &remote);
				return;
			}
			/* Short-IDs are minted by the main so they are globally
			 * unique (§12). The main allocates one now; a relay defers
			 * the join and asks the main for an id first. */
			if (!nb_role_is_main()) {
				nb_route_request_id(p, &remote);
				return;
			}

			uint16_t sid = nb_alloc_short_id(p);

			if (sid == 0U) {
				LOG_ERR("%s: short-id space exhausted — join refused",
					p->name);
				return;
			}
			p->join_cfg.assign_short_id = sid;

			uint32_t act = remappr_join_hello(&p->join, &remote, now);

			if (!(act & REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID)) {
				nb_release_short_id(p, sid); /* incompatible peer */
				nb_run_actions(p, act, now);
				return;
			}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
			/* §N4c mode-A: a follower advertising CAP_POSITION forwards
			 * raw positions; cache its short-id -> UID so the RX resolve
			 * path maps its events to a cluster node. A relayed
			 * descendant arrives as a NODE_DESCRIPTOR instead. */
			if (remote.caps & REMAPPR_NODE_CAP_POSITION) {
				nb_cluster_src_learn((uint8_t)sid, &remote);
			}
#endif
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
			remappr_cluster_on_member(sid, &remote); /* GET_MEMBERS */
#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
			if (nb_peer_link(p) != 0U) {
				remappr_cluster_member_on_peer(sid, nb_peer_link(p));
			}
#endif
#endif
			nb_run_actions(p, act, now);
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
			/* §19: the child advertises its config (version, crc32); its
			 * crc is the join compare key. A mismatch completes the join at
			 * once (nb_run_actions) — the child pulls on its own. A child
			 * built without config-sync sends the bare 4-byte hash: take
			 * that, or this port would sit in CONFIG_CHECK for good. */
			if (p->join.state == REMAPPR_JOIN_CONFIG_CHECK &&
			    nb_hb_base_len(p, h->len) >= 4U) {
				const uint8_t *k = (nb_hb_base_len(p, h->len) >= 8U) ? &payload[4]
										      : payload;
				uint32_t key = (uint32_t)k[0] | ((uint32_t)k[1] << 8) |
					       ((uint32_t)k[2] << 16) | ((uint32_t)k[3] << 24);

				nb_run_actions(p, remappr_join_config_hash(&p->join, key, now),
					       now);
			}
#else
			if (p->join.state == REMAPPR_JOIN_CONFIG_CHECK &&
			    nb_hb_base_len(p, h->len) >= 4U) {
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
		uint16_t granted;

		switch (h->type) {
		case REMAPPR_PKT_HELLO: {
			struct remappr_hello remote;

			if (remappr_hello_decode(payload, h->len, &remote) !=
			    REMAPPR_NP_OK) {
				return;
			}
			p->peer_caps = remote.caps; /* §N4b-2: gate the HB tail */
			p->peer_positions = (uint16_t)(remote.rows * remote.cols);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
			p->fnr_peer_functions = remote.function_bits;
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
			remappr_app_loop_wake(); /* a gamepad may be taken now, or no more */
#endif
#endif
			nb_cluster_on_hello(&remote);
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
			/* §5.9 same-major rule. shortcut: the parent's major stands for
			 * the coordinator's; differs only behind a relay of another fw. */
			remappr_cluster_on_parent(remote.has_cluster, remote.fw_major);
#endif
			if (remappr_proto_negotiate(REMAPPR_NODE_PROTO_VERSION,
						    REMAPPR_NODE_PROTO_VERSION,
						    remote.proto_min,
						    remote.proto_max) < 0) {
				LOG_ERR("%s: no common version with main (§36)",
					p->name);
				return;
			}
			nb_send_hello(p); /* reply with ours */
			/* A joined child stays joined: a parent HELLO is either a caps
			 * refresh (re-HELLO after a COMMIT or role change), which the
			 * parent answers with nothing more, or a rebooted parent
			 * restarting our join, which answers our reply with a fresh
			 * NODE_INFO. Dropping to HELLO_SENT here stranded us after every
			 * refresh: no resync, every input refused, until a reset. Ask for
			 * the time at once: should that NODE_INFO get lost, the SYNC_RESP
			 * behind it names our id too (below). */
			if (p->child < NB_CHILD_ASSIGNED) {
				p->child = NB_CHILD_HELLO_SENT;
			} else {
				nb_send_sync_req(p, now);
			}
			return;
		}
		case REMAPPR_PKT_NODE_INFO:
			/* Not before the parent's HELLO: without its caps and version we
			 * would join and send nothing (it can answer our own HELLO while
			 * its HELLO went out before we listened). Our silence departs its
			 * port, and its next join starts with a HELLO again. */
			if (h->len >= 2 && p->child != NB_CHILD_IDLE) {
				granted = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);
assigned:
				p->my_short_id = granted;
				p->child = NB_CHILD_ASSIGNED;
				/* A (re)join, and the parent's clock may have restarted with
				 * it: a parent that reboots inside the heartbeat timeout
				 * never made us depart, so the estimate still held its
				 * pre-reboot offset, off by its old uptime. The EMA closes a
				 * quarter of that per resync, so mode-A stamps stayed wrong
				 * for tens of seconds (on HW every follower tap resolved as a
				 * hold for >15 s). Start over: this join's first SYNC sample
				 * seeds the offset outright. */
				remappr_timesync_init(&p->ts);
				p->sync_pending = false;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
				nb_fnr_rejoined();
#endif
				LOG_INF("%s: assigned short-id %u", p->name,
					p->my_short_id);
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
				/* The uplink re-reads the link now, not on the next input. */
				remappr_app_loop_wake();
#endif
				/* §23: kick off the two-way time-sync exchange. */
				nb_send_sync_req(p, now);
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
			/* The parent addresses it to the id it granted us, 0 before that.
			 * Not ours: it restarted, and the NODE_INFO with the new id was
			 * lost. Every parent since the first release fills this in. */
			if (h->dst != p->my_short_id && h->dst != 0U && h->dst <= NB_SID_MAX) {
				granted = h->dst;
				goto assigned;
			}
			bool have = remappr_timesync_compute(resp.t1, resp.t2, resp.t3, t4,
							     &sample) == REMAPPR_NP_OK;
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
			/* §8.4: the RESP waits for the follower's next POLL (up to
			 * 40 ms), which skews this exchange; the POLL echo gives the
			 * offset, the RESP only the parent's root offset to chain to. */
			if (p->link == &nb_esb_ops) {
				have = nb_esb_time_sample(t4, &sample);
			}
#endif
			if (have &&
			    !remappr_timesync_update(&p->ts, &sample,
						     resp.parent_root_offset)) {
				/* §5.2 gate dropped this sample (bad or burst-skewed
				 * delay); the estimate is unchanged, liveness already
				 * refreshed in nb_process_frame. */
				LOG_DBG("%s: timesync sample gated (delay %d us)",
					p->name, sample.delay_us);
			}
			if (p->child == NB_CHILD_ASSIGNED) {
				/* Logged once per join, not on every 1 s resync. */
				LOG_INF("%s: child READY (offset %d us, root %d us)",
					p->name, p->ts.offset_to_parent,
					p->ts.root_offset);
			}
			if (p->child >= NB_CHILD_ASSIGNED) {
				p->child = NB_CHILD_READY;
				p->ready = true;
			}
			return;
		}
		case REMAPPR_PKT_HEARTBEAT:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
			/* §19: the parent advertises its config (version, crc32). If
			 * we are behind, pull it. A READY link counts too: a parent's
			 * re-HELLO (each COMMIT asks for one) leaves us HELLO_SENT
			 * while the link stays up, and a config change is exactly
			 * when a pull is due. */
			if (nb_hb_base_len(p, h->len) >= 8U &&
			    (p->child >= NB_CHILD_ASSIGNED || p->ready)) {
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
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_XFER)
		case REMAPPR_PKT_CLUSTER_KEY:
			nb_ckey_on_xfer(p, payload, h->len); /* never forwarded */
			return;
#endif
#if NB_FORGET
		case REMAPPR_PKT_CLUSTER_REMOVED:
			nb_forget_on_removed(p, h->len); /* never forwarded */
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

/* One COBS decode classifies and parses the frame (the record-level parser reads
 * the CONTROL header + CRC straight out of @c dec). Liveness is refreshed only by
 * a frame whose CRC checks out, so line noise cannot keep a dead link alive. */
static void nb_process_frame(struct nb_port *p, const uint8_t *frame, size_t len,
			     uint32_t now)
{
	uint8_t dec[REMAPPR_CTRL_RECORD_MAX];
	int dl = remappr_cobs_decode(frame, len, dec, sizeof(dec));

	if (dl < 0) {
		LOG_DBG("%s: bad COBS frame (%d)", p->name, dl);
		return;
	}

	if (dl == REMAPPR_INPUT_EVENT_LEN + 1) {
		/* Fast path: already decoded — verify CRC-8 and decode in place. */
		struct remappr_input_event ev;

		if (remappr_crc8_ccitt(dec, REMAPPR_INPUT_EVENT_LEN) !=
		    dec[REMAPPR_INPUT_EVENT_LEN]) {
			LOG_DBG("%s: input CRC fail", p->name);
			return;
		}
		p->last_rx_ms = now;
		if (remappr_input_event_decode(dec, &ev) == REMAPPR_NP_OK) {
			nb_handle_input(p, &ev);
		}
	} else {
		struct remappr_ctrl_header h;
		const uint8_t *payload;

		if (remappr_ctrl_parse_record(dec, (size_t)dl, &h, &payload) ==
		    REMAPPR_NP_OK) {
			p->last_rx_ms = now;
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