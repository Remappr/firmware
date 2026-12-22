// pattern-check: skip Strategy extended — cluster_ops mirrors host_ops; wire constants + one struct + one setter
/*
 * RUCP CLUSTER namespace (0x0C, docs/plans/universal-device-model.md §7.1): the wire
 * constants, the records it carries, and the ops the cluster service fills.
 * Frozen at ns_version 1; append only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_NS_H_
#define REMAPPR_CLUSTER_NS_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/cluster_latency.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The CLUSTER namespace's manifest ns_version. */
#define REMAPPR_CLUSTER_NS_VERSION 1U

/** CLUSTER verbs (§7.1). MERGE and RELAY land with the relay (D3 part 4) and
 *  answer ERR_CMD until then. */
enum remappr_cluster_verb {
	REMAPPR_CLUSTER_GET_INFO    = 0x01,
	REMAPPR_CLUSTER_GET_MEMBERS = 0x02,
	REMAPPR_CLUSTER_SET_ID      = 0x03, /* sealed: u64 id (0 = clear) */
	REMAPPR_CLUSTER_SET_SIDE    = 0x04, /* sealed: u16 short_id, u8 side */
	REMAPPR_CLUSTER_SPLIT       = 0x05, /* sealed: u16 short_id */
	REMAPPR_CLUSTER_MERGE       = 0x06,
	REMAPPR_CLUSTER_RELAY       = 0x07,
	REMAPPR_CLUSTER_GET_LATENCY = 0x08, /* u16 short_id, u8 flags (§11.1) */
	REMAPPR_CLUSTER_PEER_PAIR   = 0x09, /* sealed: u8 seconds, 0 = end (§8.4) */
	REMAPPR_CLUSTER_REKEY       = 0x0A, /* sealed: no args; a member was removed */
	REMAPPR_CLUSTER_FORGET      = 0x0B, /* sealed: u16 short_id (0xFFFF = the peer) */
};

/** GET_LATENCY (§11.1, coordinator): one member's capture → arrival histogram.
 *  arg: u16 short_id, u8 flags. Reply: u8 version, u16 short_id, u8 link
 *  (REMAPPR_CLUSTER_LINK_*), u8 bucket_count, u8 first_log2, then bucket_count
 *  u16 counts; bucket k counts latencies below 2^(first_log2 + k) µs that no
 *  lower bucket took, the last one everything above. An unknown member is
 *  ERR_ARG. */
#define REMAPPR_CLUSTER_LATENCY_VERSION    1U
#define REMAPPR_CLUSTER_LATENCY_ARG_LEN    3U
#define REMAPPR_CLUSTER_LATENCY_HDR_LEN    6U
#define REMAPPR_CLUSTER_LATENCY_FLAG_CLEAR 0x01U /* zero the counts after the read */

/** GET_CLUSTER_INFO reply: u64 id, u8 id_source, u8 mode, u8 fwd_mode,
 *  u16 coordinator, u8 member_count, u8 my_short_id, u8 my_side, u8 flags,
 *  u8 my_side_source (D7, appended: enum remappr_side_source). */
#define REMAPPR_CLUSTER_INFO_LEN 18U

/** GET_CLUSTER_INFO mode: coordinated while a cluster link is up, else alone. */
#define REMAPPR_CLUSTER_MODE_COORDINATED 0U
#define REMAPPR_CLUSTER_MODE_ALONE       1U

/** GET_CLUSTER_INFO flags. */
#define REMAPPR_CLUSTER_FLAG_LOCKED 0x01U /* the id is the locked build id */
#define REMAPPR_CLUSTER_FLAG_SKEW   0x02U /* a member runs alone on its version */
#define REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT 0x04U /* my_side is the complement of the
						   * claimed one (§5.2) */
#define REMAPPR_CLUSTER_FLAG_BLE_PEER 0x08U /* this image's peer link is BLE (§8.5):
					     * the app labels pairing >= 7.5 ms */
#define REMAPPR_CLUSTER_FLAG_KEY_HELD 0x10U /* this node holds a cluster key (F7) */
#define REMAPPR_CLUSTER_FLAG_KEY_APP  0x20U /* the app makes the key (CLUSTER_KEY_APP):
					     * it writes one to the coordinator */
#define REMAPPR_CLUSTER_FLAG_COORDINATOR 0x40U /* this node is the coordinator now */

/** GET_MEMBERS request: u8 start. Reply: u8 total, u8 count, then count member
 *  records of REMAPPR_CLUSTER_MEMBER_LEN bytes: u16 short_id, u8 uid[8],
 *  u8 side, u32 function_bits, u8 link, u8 role, u8 battery_soc, u8 fw_major,
 *  u8 fw_minor, u8 fw_patch, u16 position_base. A page holds at most
 *  REMAPPR_CLUSTER_MEMBERS_PER_PAGE, so it fits the 48-byte unsealed chunk. */
#define REMAPPR_CLUSTER_MEMBERS_HDR_LEN  2U
#define REMAPPR_CLUSTER_MEMBER_LEN       23U
#define REMAPPR_CLUSTER_MEMBERS_PER_PAGE 2U

/** Member link: how the answering node reaches it. */
#define REMAPPR_CLUSTER_LINK_SELF     0U
#define REMAPPR_CLUSTER_LINK_NODE_BUS 1U
#define REMAPPR_CLUSTER_LINK_ESB_PEER 2U /* §8.4: an esb-peer port of this node */
#define REMAPPR_CLUSTER_LINK_BLE_PEER 3U /* §8.5: a ble-peer port of this node */

/** Unknown values in a member record. */
#define REMAPPR_CLUSTER_BATTERY_UNKNOWN 0xFFU
#define REMAPPR_CLUSTER_BASE_UNKNOWN    0xFFFFU

/** CLUSTER.RELAY (§7.3): arg = a whole 0xE2 frame for a member, its UCH
 *  target_node = the member's cluster short-id; the reply's data = the
 *  member's 0xE2 reply frame, one per reply (a fragmented member reply comes
 *  as several replies to the one request). The member treats a write as on
 *  its own USB: sealed with the app's session when its auth is on. */
#define REMAPPR_CLUSTER_RELAY_TIMEOUT_MS 500U

/** The fixed cost of nesting a frame in CLUSTER.RELAY: tag + UCH + request
 *  header on the way in, + response header on the way back (§7.4). The client
 *  subtracts it from the member's chunk sizes (ruling 2026-11-19). */
#define REMAPPR_CLUSTER_RELAY_REQ_OVERHEAD  13U
#define REMAPPR_CLUSTER_RELAY_RESP_OVERHEAD 15U

/** NS_CLUSTER events (class REMAPPR_CONTROL_EVT_CLASS_CLUSTER). Payload:
 *  u16 short_id, u8 uid_len, uid[uid_len] (uid_len 0 when not known).
 *  CONFIG_REFUSED (§5.5: this member keeps its own config) carries, in place of
 *  the uid, 9 bytes: u32 version, u32 crc, u8 reason (REMAPPR_CLUSTER_REFUSE_*). */
#define REMAPPR_CLUSTER_EVENT_MEMBER_JOINED       0x01U
#define REMAPPR_CLUSTER_EVENT_MEMBER_LEFT         0x02U
#define REMAPPR_CLUSTER_EVENT_COORDINATOR_CHANGED 0x03U
#define REMAPPR_CLUSTER_EVENT_CONFIG_REFUSED      0x04U
#define REMAPPR_CLUSTER_EVENT_DATA_MAX            9U
#define REMAPPR_CLUSTER_EVENT_MAX_LEN             (3U + REMAPPR_CLUSTER_EVENT_DATA_MAX)

/** Why a member kept its own config instead of the coordinator's (§5.5, §5.9). */
#define REMAPPR_CLUSTER_REFUSE_DEVICE 0x01U /* names another personality */
#define REMAPPR_CLUSTER_REFUSE_TABLE  0x02U /* a table, or a key count, not for this member */
#define REMAPPR_CLUSTER_REFUSE_SIZE   0x03U /* larger than this member holds */
#define REMAPPR_CLUSTER_REFUSE_MAJOR  0x04U /* the coordinator runs another major */
#define REMAPPR_CLUSTER_REFUSE_STORE  0x05U /* not stored (version, flash) */

/** SET_SIDE / SPLIT short_id meaning "this node". */
#define REMAPPR_CLUSTER_SELF 0U

struct remappr_cluster_info {
	uint64_t id;
	uint8_t  id_source;    /**< enum remappr_cluster_id_source */
	uint8_t  mode;         /**< REMAPPR_CLUSTER_MODE_* */
	uint8_t  fwd_mode;     /**< personality fwd_mode */
	uint16_t coordinator;  /**< the coordinator's id in the roster */
	uint8_t  member_count;
	uint8_t  my_short_id;
	uint8_t  my_side;      /**< REMAPPR_SIDE_*, the side this node runs */
	uint8_t  flags;        /**< REMAPPR_CLUSTER_FLAG_* */
	uint8_t  my_side_source; /**< enum remappr_side_source of the claimed side */
};

struct remappr_cluster_member {
	uint16_t short_id;
	uint8_t  uid[8];
	uint8_t  side;
	uint32_t function_bits;
	uint8_t  link;          /**< REMAPPR_CLUSTER_LINK_* */
	uint8_t  role;          /**< roster role byte */
	uint8_t  battery_soc;   /**< 0..100, REMAPPR_CLUSTER_BATTERY_UNKNOWN */
	uint8_t  fw_major;
	uint8_t  fw_minor;
	uint8_t  fw_patch;
	uint16_t position_base; /**< REMAPPR_CLUSTER_BASE_UNKNOWN until placed */
};

/** CLUSTER-namespace ops (subsys/remappr/cluster fills them). */
struct remappr_control_cluster_ops {
	void (*info)(void *user, struct remappr_cluster_info *out);
	/** Members from @p start, up to @p cap into @p out; *@p total = all.
	 *  @return how many were written. */
	uint8_t (*members)(void *user, uint8_t start, struct remappr_cluster_member *out,
			   uint8_t cap, uint8_t *total);
	/** @return 0, or -EPERM when the id is locked. */
	int (*set_id)(void *user, uint64_t id);
	/** @return 0, -EINVAL (not this node, or a bad side), -EPERM (strapped). */
	int (*set_side)(void *user, uint16_t short_id, uint8_t side);
	/** @return 0, -EINVAL (not this node), -EPERM (locked), -EBUSY (wired). */
	int (*split)(void *user, uint16_t short_id);
	/** Relay @p frame to the member it names. @return 0 when sent (the reply
	 *  follows later, on the request's own path), -EINVAL (malformed, or
	 *  this node), -EBUSY (a relay is outstanding). NULL: no relay. */
	int (*relay)(void *user, const uint8_t *frame, size_t len);
	/** Member @p short_id's latency histogram into @p out and its link into
	 *  @p link, zeroed after the copy when @p clear. @return 0, or -EINVAL for
	 *  no such member. NULL: no histograms in this image. */
	int (*latency)(void *user, uint16_t short_id, bool clear, struct remappr_lat_hist *out,
		       uint8_t *link);
	/** Pair with the ESB peer for @p seconds (0 ends it). @return 0, or a
	 *  negative errno. NULL: no peer link in this image. */
	int (*peer_pair)(void *user, uint8_t seconds);
	/** A member was removed (F7-Q7): the coordinator makes a new device
	 *  cluster key and sends it to the members left. @return 0, or -EPERM
	 *  when this node is not the coordinator. NULL: the key is not made by
	 *  the device in this image. */
	int (*rekey)(void *user);
	/** Remove member @p short_id (F7): tell it, drop its peer bond, then
	 *  re-key (device-made key). REMAPPR_NODE_BUS_FORGET_PEER forgets the
	 *  peer link's bond whether it is linked or not. @return 0 (done on the
	 *  node_bus thread), -EPERM (not the coordinator), -EINVAL (no such
	 *  member), -EBUSY (online but not a direct peer: a wired or deeper
	 *  member, or a forget still running). NULL: no peer link in this image. */
	int (*forget)(void *user, uint16_t short_id);
};

struct remappr_control;

/** Wire the CLUSTER namespace (subsys/remappr/cluster does it). */
void remappr_control_set_cluster_ops(struct remappr_control *c,
				     const struct remappr_control_cluster_ops *ops, void *user);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_NS_H_ */
