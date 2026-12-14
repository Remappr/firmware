/*
 * lib/peer_link follower: helpers shared by follower.c (lifecycle, handshakes,
 * downlink) and follower_tx.c (queues, frame choice, sweep).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PEER_LINK_FOLLOWER_INTERNAL_H_
#define REMAPPR_PEER_LINK_FOLLOWER_INTERNAL_H_

#include <remappr/peer_link.h>

/** True once @p at is reached (wrap-safe). */
static inline bool pl_due(uint32_t now, uint32_t at)
{
	return (int32_t)(now - at) >= 0;
}

static inline uint32_t pl_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

int pl_set_state(struct remappr_plink *link, enum remappr_plink_state st);
void pl_pend_clear(struct remappr_plink *link);
/** Build an unsealed PAIR frame (@p len payload bytes, 0 = a handshake poll)
 *  into the pending slot. */
int pl_pend_pair(struct remappr_plink *link, uint8_t pipe, uint8_t kind,
		 const uint8_t *payload, size_t len);
/** Issue the handshake the state owes (PAIR_REQ, or SESSION_REQ when bonded
 *  without a session), fresh crypto. */
int pl_issue_handshake(struct remappr_plink *link, uint32_t now);
/** Start (or restart) the channel sweep. @return ACT_STATE if it changed. */
int pl_search(struct remappr_plink *link, uint32_t now);
/** The session is up: LINKED, and every input kind in use goes out again. */
int pl_linked(struct remappr_plink *link, uint32_t now);
/** One channel heard nothing: next channel, and pace the passes. */
void pl_sweep_step(struct remappr_plink *link, uint32_t now);
/** Handle a container the last ACK carried. */
int pl_rx_container(struct remappr_plink *link, const struct remappr_plink_txres *res,
		    struct remappr_plink_out *out);

#endif /* REMAPPR_PEER_LINK_FOLLOWER_INTERNAL_H_ */
