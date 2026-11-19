// pattern-check: skip — pure wire constants + two decision functions, no abstraction.
/*
 * Cluster identity, pure core (docs/universal-device-model.md §5.1, §5.2, §9.4).
 * No Zephyr dependency: the subsys/remappr/cluster glue owns settings, the strap
 * pin and minting; this file owns the rules, so they are unit-tested on their own.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_CLUSTER_ID_H_
#define REMAPPR_CLUSTER_ID_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Where a cluster id came from. Frozen wire values (HELLO and ROSTER_SYNC
 *  tails, GET_CLUSTER_INFO); a higher value outranks a lower one (§5.1:
 *  app > build > minted). */
enum remappr_cluster_id_source {
	REMAPPR_CLUSTER_ID_NONE   = 0, /**< no id: not in a cluster */
	REMAPPR_CLUSTER_ID_MINTED = 1, /**< random, minted by a coordinator */
	REMAPPR_CLUSTER_ID_BUILD  = 2, /**< CONFIG_REMAPPR_CLUSTER_ID */
	REMAPPR_CLUSTER_ID_APP    = 3, /**< set by the app (SET_CLUSTER_ID) */
};

/** Where a side came from (§5.2). Frozen wire values; higher outranks lower. */
enum remappr_side_source {
	REMAPPR_SIDE_SRC_NONE     = 0,
	REMAPPR_SIDE_SRC_INFERRED = 1, /**< USB-half rule / complement (D7) */
	REMAPPR_SIDE_SRC_STORED   = 2, /**< SET_SIDE or the product JSON */
	REMAPPR_SIDE_SRC_STRAP    = 3, /**< side-gpios, fixed by the PCB */
};

/** Side values: a member index in side order (0 = left, 1 = right, 2.. for N
 *  members). */
#define REMAPPR_SIDE_LEFT  0U
#define REMAPPR_SIDE_RIGHT 1U
#define REMAPPR_SIDE_NONE  0xFFU

/** A cluster id with its source. id 0 always means NONE. */
struct remappr_cluster_id {
	uint64_t id;
	uint8_t  source; /**< enum remappr_cluster_id_source */
};

/**
 * Should a node holding @p mine take @p peer's id (§5.1)?
 *
 * - Never an empty peer id, never the same id.
 * - An app-set id, or a BUILD id under the build lock (@p mine_locked), never
 *   re-adopts by itself.
 * - A peer id with a higher source wins (app > build > minted > none).
 * - At equal source the coordinator's id wins (@p peer_is_coordinator).
 */
bool remappr_cluster_id_should_adopt(const struct remappr_cluster_id *mine,
				     const struct remappr_cluster_id *peer,
				     bool peer_is_coordinator, bool mine_locked);

/**
 * The id a node boots with: the higher-source of the @p stored one (settings)
 * and the @p build_id (CONFIG_REMAPPR_CLUSTER_ID, 0 = none). A stored BUILD id
 * is replaced by this image's own build id, so a reflash with a new id takes it.
 */
struct remappr_cluster_id remappr_cluster_id_boot(const struct remappr_cluster_id *stored,
						  uint64_t build_id);

/** cluster_mode, TBL_PERSONALITY byte 3 (§5.4). 0 is every older blob's
 *  reserved byte, so AUTO is the default. */
#define REMAPPR_CLUSTER_MODE_AUTO  0U /* coordinated, alone while the uplink is down */
#define REMAPPR_CLUSTER_MODE_ALONE 1U /* always alone: resolve and type locally */

/** cluster_power, TBL_PERSONALITY byte 4 (§5.8); 0 (every older blob) = AUTO. */
#define REMAPPR_CLUSTER_POWER_AUTO   0U /* FOLLOW on a wired link (every link today) */
#define REMAPPR_CLUSTER_POWER_FOLLOW 1U /* a follower takes the coordinator's level */
#define REMAPPR_CLUSTER_POWER_OWN    2U /* each member its own clock; HELD still counts */

/** A debounced flag (§5.4 failover hysteresis): the output follows the input
 *  only once the input has held its new value for the hold time, both ways. */
struct remappr_cluster_hyst {
	bool    out;   /**< the debounced output */
	bool    want;  /**< the input last seen */
	int64_t since; /**< when the input took that value */
};

/** Feed @p in at @p now_ms. @return the output after this step. */
bool remappr_cluster_hyst_step(struct remappr_cluster_hyst *h, bool in, int64_t now_ms,
			       uint32_t hold_ms);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_ID_H_ */
