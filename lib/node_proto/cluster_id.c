// pattern-check: skip — two pure guard-clause rules, no abstraction.
/*
 * Cluster identity rules (see lib/node_proto/include/remappr/cluster_id.h, §5.1).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/cluster_id.h>

bool remappr_cluster_id_should_adopt(const struct remappr_cluster_id *mine,
				     const struct remappr_cluster_id *peer,
				     bool peer_is_coordinator, bool mine_locked)
{
	if (mine == NULL || peer == NULL) {
		return false;
	}
	if (peer->id == 0U || peer->source == REMAPPR_CLUSTER_ID_NONE ||
	    peer->id == mine->id) {
		return false;
	}
	if (mine->source == REMAPPR_CLUSTER_ID_APP) {
		return false;
	}
	if (mine->source == REMAPPR_CLUSTER_ID_BUILD && mine_locked) {
		return false;
	}
	if (peer->source != mine->source) {
		return peer->source > mine->source;
	}
	return peer_is_coordinator;
}

struct remappr_cluster_id remappr_cluster_id_boot(const struct remappr_cluster_id *stored,
						  uint64_t build_id)
{
	const struct remappr_cluster_id none = {0};
	const struct remappr_cluster_id build = {
		.id = build_id,
		.source = REMAPPR_CLUSTER_ID_BUILD,
	};
	const struct remappr_cluster_id s =
		(stored != NULL && stored->id != 0U) ? *stored : none;

	if (s.source == REMAPPR_CLUSTER_ID_APP) {
		return s;
	}
	return (build_id != 0U) ? build : s;
}

bool remappr_cluster_hyst_step(struct remappr_cluster_hyst *h, bool in, int64_t now_ms,
			       uint32_t hold_ms)
{
	if (in != h->want) {
		h->want = in;
		h->since = now_ms;
	}
	if (in != h->out && now_ms - h->since >= (int64_t)hold_ms) {
		h->out = in;
	}
	return h->out;
}

uint8_t remappr_side_complement(const struct remappr_side_claim *peer, uint8_t side_count)
{
	if (side_count != 2U || peer->side > REMAPPR_SIDE_RIGHT ||
	    peer->source == REMAPPR_SIDE_SRC_NONE ||
	    (peer->flags & REMAPPR_SIDE_FLAG_COMPLEMENT) != 0U) {
		return REMAPPR_SIDE_NONE;
	}
	return peer->side ^ 1U;
}

/* Does @p own keep a side @p peer claims too? */
static bool side_keeps(const struct remappr_side_claim *own,
		       const struct remappr_side_claim *peer)
{
	const bool own_usb = (own->flags & REMAPPR_SIDE_FLAG_USB) != 0U;
	const bool peer_usb = (peer->flags & REMAPPR_SIDE_FLAG_USB) != 0U;

	if (own->source != peer->source) {
		return own->source > peer->source;
	}
	if (own_usb != peer_usb) {
		return own_usb;
	}
	return own->coordinator || !peer->coordinator;
}

uint8_t remappr_side_effective(const struct remappr_side_claim *own,
			       const struct remappr_side_claim *peer, uint8_t side_count)
{
	if (own->side == REMAPPR_SIDE_NONE || own->side != peer->side ||
	    side_keeps(own, peer)) {
		return own->side;
	}
	return (side_count == 2U && own->side <= REMAPPR_SIDE_RIGHT) ? (own->side ^ 1U)
								   : REMAPPR_SIDE_NONE;
}
