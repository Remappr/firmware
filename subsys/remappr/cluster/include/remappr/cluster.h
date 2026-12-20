// pattern-check: skip — service API declarations only.
/*
 * Cluster identity service (subsys/remappr/cluster, docs/plans/universal-device-model.md
 * §5.1, §5.2): this node's cluster id and side. The rules live in the pure core
 * (lib/node_proto/include/remappr/cluster_id.h); this service persists the id and reads the strap.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_H_
#define REMAPPR_CLUSTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/cluster_id.h>
#include <remappr/cluster_ns.h>

#ifdef __cplusplus
extern "C" {
#endif

/** This node's cluster identity. */
struct remappr_cluster_ident {
	struct remappr_cluster_id id;
	bool    locked;      /**< id is the locked build id (§5.1) */
	uint8_t side;        /**< the side this half runs, REMAPPR_SIDE_* */
	uint8_t side_source; /**< enum remappr_side_source of the claimed side */
	uint8_t side_flags;  /**< REMAPPR_SIDE_FLAG_* (CONFLICT: side is not the claimed one) */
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

/** §5.2: this half's HEARTBEAT side tail (REMAPPR_NODE_HB_SIDE_LEN bytes) into
 *  @p out. Samples the USB link and the role first and re-resolves the side. */
void remappr_cluster_side_tail(uint8_t *out);

/** §5.2: the side tail @p tail of the peer on node-bus port @p port, which is
 *  the coordinator when @p peer_coordinator; NULL when that peer left. */
void remappr_cluster_on_peer_side(uint8_t port, const uint8_t *tail, bool peer_coordinator);

/** §5.2: the side map has @p count sides (the keyboard's config). A half with
 *  no side map (0, the default) never infers one; a complement needs two. */
void remappr_cluster_set_side_count(uint8_t count);

/** The USB device state changed (configured, suspended, reset): resolve the
 *  side from a work item, so a half with no link infers too (§5.2). */
void remappr_cluster_on_usb_change(void);

/** Put this node's UID, the CLUSTER_ID and SIDE caps and their HELLO tails
 *  into @p hello (node_bus, before encoding its HELLO). */
void remappr_cluster_hello_fill(struct remappr_hello *hello);

/** The coordinator learned a member's identity: its HELLO on a downstream
 *  port, or a relay's NODE_DESCRIPTOR. Kept for GET_MEMBERS. */
void remappr_cluster_on_member(uint16_t short_id, const struct remappr_hello *hello);

/** A member left the roster (its short-id was released). */
void remappr_cluster_on_member_left(uint16_t short_id);

#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
/** Member @p short_id joined on a peer port: GET_MEMBERS and GET_LATENCY report
 *  @p link (REMAPPR_CLUSTER_LINK_ESB_PEER or _BLE_PEER) for it (§8.4, §8.5).
 *  Call after remappr_cluster_on_member(). */
void remappr_cluster_member_on_peer(uint16_t short_id, uint8_t link);
#endif

/** The side member @p short_id reported in its HELLO, REMAPPR_SIDE_NONE when
 *  unknown or not a member (any thread). */
uint8_t remappr_cluster_member_side(uint16_t short_id);

/** Members known now (not this node). */
uint8_t remappr_cluster_member_count(void);

/** §11.1: count one capture → arrival latency of @p us for member @p short_id
 *  (ignored for an unknown member). Any thread. CONFIG_REMAPPR_CLUSTER_LATENCY. */
void remappr_cluster_latency_record(uint16_t short_id, uint32_t us);

/** Where a member's keys start in the cluster keymap (§5.3): @p uid is its
 *  8-byte UID, NULL for this node. @return REMAPPR_CLUSTER_BASE_UNKNOWN
 *  (0xFFFF) when it is not placed. */
typedef uint16_t (*remappr_cluster_base_fn)(const uint8_t *uid);

/** The image that places members (a mode-A keyboard) reports their bases for
 *  GET_MEMBERS. Without one, every base reads unknown. */
void remappr_cluster_set_base_fn(remappr_cluster_base_fn fn);

/** The cluster's coordinator is now @p id (this node's id when it became
 *  coordinator, else the main id a ROSTER_SYNC named). */
void remappr_cluster_on_coordinator(uint16_t id);

/** One pending NS_CLUSTER event (REMAPPR_CLUSTER_EVENT_*). */
struct remappr_cluster_event {
	uint8_t  id;
	uint16_t short_id;
	uint8_t  uid_len;
	uint8_t  uid[REMAPPR_CLUSTER_EVENT_DATA_MAX]; /* or the CONFIG_REFUSED data */
};

/** Take the oldest pending event (the host transport emits it on the run
 *  loop). @return false when there is none. */
bool remappr_cluster_event_take(struct remappr_cluster_event *out);

/** Encode @p ev's payload (u16 short_id, u8 uid_len, uid[]) into @p out.
 *  @return its length, 0 when @p cap is too small. */
size_t remappr_cluster_event_payload(const struct remappr_cluster_event *ev, uint8_t *out,
				     size_t cap);

/** §5.5: the active config came from the coordinator (CONFIG_SYNC), so this
 *  node ignores its role and cluster_mode. Read from settings; any thread. */
bool remappr_cluster_config_synced(void);

/** Store whether the active config came through CONFIG_SYNC (a host push
 *  clears it). */
void remappr_cluster_set_config_synced(bool synced);

/** This member kept its own config instead of the coordinator's @p version /
 *  @p crc (§5.5): raise CONFIG_REFUSED with @p reason (REMAPPR_CLUSTER_REFUSE_*). */
void remappr_cluster_on_config_refused(uint32_t version, uint32_t crc, uint8_t reason);

/** §5.9: false when this node's coordinator (its parent's HELLO) runs another
 *  firmware major. True while that is unknown (no parent, or no cluster tail). */
bool remappr_cluster_coordinator_major_ok(void);

/** A parent's HELLO (on the upstream port): its firmware version, for the
 *  same-major rule (§5.9). @p has_tail false clears it. */
void remappr_cluster_on_parent(bool has_tail, uint8_t fw_major);

/** Serve the relayed frames and replies queued for this node (§7.3); the
 *  control poll calls it on the dispatch thread. */
void remappr_cluster_relay_poll(void);

/** A coordinator admitted a member: mint and persist an id if this node has
 *  none. @return true when minted. */
bool remappr_cluster_mint_if_none(void);

/** The coordinator removed this node (CLUSTER_REMOVED, F7): forget the side
 *  and mint a new cluster id (an id fixed at build time stays), so the node
 *  stands alone. */
void remappr_cluster_on_removed(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_H_ */
