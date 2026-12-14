// pattern-check: skip — pure wire-format structs + serde decls (frozen wire),
// sibling of route/hello; no GoF abstraction in a wire header.
/*
 * Remappr node-bus cluster roster (§5) — the shared topology model.
 *
 * ONE topology model, TWO transports: the elected main maintains the table of
 * every cluster member (short-id + §5 election-role byte) and floods it as a
 * ROSTER_SYNC snapshot over the USART node-bus whenever it changes, so every
 * node holds the full cluster view (which peer is MASTER included). The same
 * role byte rides the 2.4 GHz link to the dongle (REMAPPR_RADIO_REPORT_ROLE)
 * so the §5.9 host roster tracks live elections too — not just the role seeded
 * at pair time.
 *
 * Pure decision core (no Zephyr deps): serde + table ops only; the node_bus
 * glue owns when to flood and how to cache.
 *
 * Wire payload (CONTROL frame type REMAPPR_PKT_ROSTER_SYNC, little-endian,
 * frozen — append fields only after `count` entries):
 *     u8  version   (= REMAPPR_ROSTER_VERSION)
 *     u8  epoch     (election epoch low byte — newer epoch replaces older)
 *     u16 main_id   (short-id of the elected main)
 *     u8  count
 *     u8  flags     (REMAPPR_ROSTER_FLAG_*; was reserved 0, old readers ignore it)
 *     count × { u16 node_id, u8 role, u8 personality }
 *     u64 cluster_id, u8 id_source   iff flags & REMAPPR_ROSTER_FLAG_CLUSTER
 *                                    (docs/plans/universal-device-model.md §5.1)
 *     u32 config_version, u32 config_crc
 *                                    iff flags & REMAPPR_ROSTER_FLAG_CONFIG: the
 *                                    coordinator's active config, so a member
 *                                    adopts only what a MAC'd roster names (§5.5)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_ROSTER_H_
#define REMAPPR_NODE_ROSTER_H_

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Wire format version. */
#define REMAPPR_ROSTER_VERSION 1U

/** Fixed header ahead of the entries. */
#define REMAPPR_ROSTER_WIRE_MIN 6U

/** flags bit: the coordinator's cluster id follows the entries. */
#define REMAPPR_ROSTER_FLAG_CLUSTER 0x01U

/** Cluster tail after the entries: u64 cluster_id | u8 id_source. */
#define REMAPPR_ROSTER_CLUSTER_WIRE 9U

/** flags bit: the coordinator's config identity follows the cluster tail. */
#define REMAPPR_ROSTER_FLAG_CONFIG 0x02U

/** Config tail: u32 config_version | u32 config_crc. */
#define REMAPPR_ROSTER_CONFIG_WIRE 8U

/** One wire entry: u16 node_id | u8 role | u8 personality. */
#define REMAPPR_ROSTER_ENTRY_WIRE 4U

/** Table capacity. Bounded by the CONTROL payload budget
 *  ((REMAPPR_CTRL_MAX_PAYLOAD - header) / entry = 30); kept small — a cluster
 *  is a handful of boards. */
#ifndef REMAPPR_ROSTER_MAX
#define REMAPPR_ROSTER_MAX 16U
#endif

/** One cluster member. `role` is the §5 election-role low byte
 *  (enum remappr_node_role mask); `personality` is the input personality
 *  (0 = unknown). */
struct remappr_roster_entry {
	uint16_t node_id;
	uint8_t  role;
	uint8_t  personality;
};

/** The cluster roster — main-authoritative, cached by every node. */
struct remappr_roster {
	uint16_t main_id;
	uint8_t  epoch;
	uint8_t  count;
	struct remappr_roster_entry entries[REMAPPR_ROSTER_MAX];
	/* The coordinator's cluster id (§5.1); on the wire iff has_cluster. */
	bool     has_cluster;
	uint64_t cluster_id;
	uint8_t  id_source; /**< enum remappr_cluster_id_source */
	/* The coordinator's active config (§5.5); on the wire iff has_config. */
	bool     has_config;
	uint32_t config_version;
	uint32_t config_crc;
};

/** Find @p node_id; returns the entry or NULL. */
const struct remappr_roster_entry *
remappr_roster_find(const struct remappr_roster *r, uint16_t node_id);

/**
 * Insert or update one member. @return true when the table changed (new entry
 * or a differing role/personality — the "flood needed" signal), false when it
 * was a no-op or the table is full (a full table drops the newcomer; the cap
 * is a deliberate bound, not an error path).
 */
bool remappr_roster_upsert(struct remappr_roster *r, uint16_t node_id,
			   uint8_t role, uint8_t personality);

/** Remove one member. @return true when it was present. */
bool remappr_roster_remove(struct remappr_roster *r, uint16_t node_id);

/**
 * Serialize @p r into a ROSTER_SYNC CONTROL payload.
 * @return payload length, or -1 when @p out_cap is too small.
 */
int remappr_roster_encode(const struct remappr_roster *r,
			  uint8_t *out, size_t out_cap);

/**
 * Deserialize a ROSTER_SYNC payload into @p r (fully replaces it — snapshots,
 * not deltas). Entries beyond REMAPPR_ROSTER_MAX are dropped (count clamps).
 * @return 0, or -1 on a short/garbled/unknown-version payload (@p r is then
 * left untouched).
 */
int remappr_roster_decode(const uint8_t *in, size_t len,
			  struct remappr_roster *r);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_ROSTER_H_ */
