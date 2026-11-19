// pattern-check: skip — two pure guard-clause rules, no abstraction.
/*
 * Cluster identity rules (see include/remappr/cluster_id.h, §5.1).
 *
 * SPDX-License-Identifier: Apache-2.0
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
