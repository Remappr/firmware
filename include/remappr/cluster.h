// pattern-check: skip — service API declarations only.
/*
 * Cluster identity service (subsys/remappr/cluster, docs/universal-device-model.md
 * §5.1, §5.2): this node's cluster id and side. The rules live in the pure core
 * (include/remappr/cluster_id.h); this service persists the id and reads the strap.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_CLUSTER_H_
#define REMAPPR_CLUSTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/cluster_id.h>

#ifdef __cplusplus
extern "C" {
#endif

/** This node's cluster identity. */
struct remappr_cluster_ident {
	struct remappr_cluster_id id;
	bool    locked;      /**< id is the locked build id (§5.1) */
	uint8_t side;        /**< REMAPPR_SIDE_* */
	uint8_t side_source; /**< enum remappr_side_source */
};

/** Load the stored id and read the strap. Called by remappr_node_bus_init(). */
int remappr_cluster_init(void);

/** A snapshot of this node's identity (any thread). */
void remappr_cluster_ident_get(struct remappr_cluster_ident *out);

/** The cluster id, 0 when not in a cluster (any thread). */
uint64_t remappr_cluster_id_get(void);

/** A peer's id was heard (its HELLO, or the coordinator's ROSTER_SYNC): adopt
 *  and persist it when the §5.1 rules say so. @return true when adopted. */
bool remappr_cluster_on_peer_id(const struct remappr_cluster_id *peer,
				bool peer_is_coordinator);

struct remappr_hello;

/** Put this node's UID, the CLUSTER_ID and SIDE caps and their HELLO tails
 *  into @p hello (node_bus, before encoding its HELLO). */
void remappr_cluster_hello_fill(struct remappr_hello *hello);

/** A coordinator admitted a member: mint and persist an id if this node has
 *  none. @return true when minted. */
bool remappr_cluster_mint_if_none(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_H_ */
