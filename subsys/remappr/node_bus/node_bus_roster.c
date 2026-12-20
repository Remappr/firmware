// pattern-check: skip — node_bus glue TU (cache + flood hooks), same split-TU
// idiom as node_bus_election.c/config_sync.c; no GoF abstraction.
/*
 * §5 cluster-roster plane (see node_bus_internal.h for the TU split).
 *
 * The elected main is the roster authority: it records every member it mints a
 * short-id for (direct-port joins + multi-hop ROUTE_UPDATE grants) plus itself,
 * and floods a ROSTER_SYNC snapshot to the whole cluster whenever the table
 * changes. Every other node just caches the latest snapshot (newest election
 * epoch wins), so the full topology — including which peer is MASTER — is
 * node-local knowledge, not dongle-only (the 2026-07-02 topology ruling).
 *
 * The same election transitions feed the role observer, which the keyboard_node
 * glue uses to push the live role byte up the 2.4 GHz link
 * (REMAPPR_RADIO_REPORT_ROLE) so the dongle's §5.9 roster tracks handovers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/node_bus.h>
#include <remappr/node_election.h>
#include <remappr/node_proto.h>
#include <remappr/node_roster.h>
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#endif

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* The cached cluster view. On the main this is authoritative; elsewhere it is
 * the last ROSTER_SYNC snapshot. Guarded by nb_roster_lock — the node_bus
 * thread writes, any thread may read via the public getter. */
static struct remappr_roster nb_roster;
static struct k_spinlock nb_roster_lock;

/* The §5 election-role our position implies. Output bits (USB/RADIO) are the
 * app glue's business — it ORs them in before pushing anywhere. */
static uint8_t nb_roster_self_role(bool is_main)
{
	return is_main ? (uint8_t)REMAPPR_ROLE_CLUSTER_MAIN
		       : (uint8_t)REMAPPR_ROLE_FOLLOWER;
}

/* Tell every role observer (the link-time list in remappr/node_bus.h). */
static void nb_roster_notify(uint8_t role)
{
	STRUCT_SECTION_FOREACH(remappr_node_bus_role_observer, o) {
		o->changed(role);
	}
}

/* Flood the current table as one broadcast snapshot (main only), out of EVERY
 * port: an elected main may have members on its upstream side too. The frame is
 * also applied locally; our own handler ignores it because we are the authority. */
static void nb_roster_flood(void)
{
	uint8_t payload[REMAPPR_ROSTER_WIRE_MIN +
			REMAPPR_ROSTER_MAX * REMAPPR_ROSTER_ENTRY_WIRE +
			REMAPPR_ROSTER_CLUSTER_WIRE + REMAPPR_ROSTER_CONFIG_WIRE +
			REMAPPR_ELECT_MAC_LEN];
	uint16_t len;
	int n;

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	/* §5.1: the coordinator's id rides every snapshot; members adopt it. */
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
#endif
	K_SPINLOCK(&nb_roster_lock) {
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
		nb_roster.has_cluster = me.id.id != 0U;
		nb_roster.cluster_id = me.id.id;
		nb_roster.id_source = me.id.source;
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC)
		/* §5.5: name our config, so a PSK cluster adopts only this one. */
		nb_roster.has_config = nb_cfg_version != 0U;
		nb_roster.config_version = nb_cfg_version;
		nb_roster.config_crc = nb_cfg_crc;
#endif
		n = remappr_roster_encode(&nb_roster, payload, sizeof(payload));
	}
	if (n <= 0) {
		return;
	}
	/* §6 N5b: authenticate the snapshot (outside the roster lock — crypto). A
	 * no-PSK cluster leaves it unchanged. */
	len = (uint16_t)n;
	if (nb_elect_mac_append(REMAPPR_PKT_ROSTER_SYNC, payload, &len,
				sizeof(payload)) != 0) {
		return;
	}

	int rc = nb_originate_control(REMAPPR_PKT_ROSTER_SYNC, REMAPPR_CTRL_BROADCAST,
				      payload, len, true);

	if (rc != 0) {
		LOG_WRN("roster flood failed (%d)", rc);
	}
	nb_ckey_send_all(); /* F7: every roster change re-offers the key */
}

void nb_roster_on_become_main(void)
{
	uint8_t role = nb_roster_self_role(true);

	K_SPINLOCK(&nb_roster_lock) {
		/* Fresh authority: start from ourselves; members re-enter as
		 * their short-id assignments replay (join / ROUTE grants). */
		nb_roster = (struct remappr_roster){
			.main_id = NB_MY_NODE_ID,
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)
			.epoch = (uint8_t)remappr_election_epoch(&nb_elect),
#endif
		};
		(void)remappr_roster_upsert(&nb_roster, NB_MY_NODE_ID, role, 0U);
	}
	nb_roster_flood();
	nb_roster_notify(role);
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	remappr_cluster_on_coordinator(NB_MY_NODE_ID);
#endif
}

void nb_roster_on_become_follower(void)
{
	/* The table stays as-is until the new main's snapshot lands. */
	nb_roster_notify(nb_roster_self_role(false));
}

void nb_roster_on_member(uint16_t short_id)
{
	bool changed;

	/* The main is keyed by its node-id, members by short-id; the allocator
	 * never mints the main's own node-id, so this guard is only defensive. */
	if (!nb_role_is_main() || short_id == NB_MY_NODE_ID) {
		return;
	}
	K_SPINLOCK(&nb_roster_lock) {
		/* A member we mint an id for is a follower until it says
		 * otherwise; make sure we are present too (covers the static
		 * NB_IS_MAIN build where no election ever fires). */
		(void)remappr_roster_upsert(&nb_roster, NB_MY_NODE_ID,
					    nb_roster_self_role(true), 0U);
		nb_roster.main_id = NB_MY_NODE_ID;
		changed = remappr_roster_upsert(
			&nb_roster, short_id,
			(uint8_t)REMAPPR_ROLE_FOLLOWER, 0U);
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	/* §5.1: a coordinator with no id mints one at its first member. */
	changed |= remappr_cluster_mint_if_none();
#endif
	nb_ckey_mint_if_none(); /* F7: and its key, sent with the flood below */
	if (changed) {
		nb_roster_flood();
	}
}

bool nb_roster_drop_member(uint16_t short_id)
{
	bool changed = false;

	if (!nb_role_is_main() || short_id == NB_MY_NODE_ID) {
		return false;
	}
	K_SPINLOCK(&nb_roster_lock) {
		changed = remappr_roster_remove(&nb_roster, short_id);
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	remappr_cluster_on_member_left(short_id);
#endif
	return changed;
}

void nb_roster_publish(void)
{
	if (nb_role_is_main()) {
		nb_roster_flood();
	}
}

/* ROSTER_SYNC handler (registered on the downstream control sink): cache the
 * snapshot. The main ignores snapshots — it is the authority (its own flood
 * loops back through the local sink; a stale ex-main's flood is superseded by
 * our next change anyway, and epoch ordering guards the followers). */
static void nb_roster_handle(const struct remappr_ctrl_header *h,
			     const uint8_t *payload, void *user)
{
	struct remappr_roster snap;
	bool fresh = false;

	ARG_UNUSED(user);

	if (nb_role_is_main()) {
		return;
	}
	/* §6 N5b: reject an un-MAC'd / forged snapshot when we hold a cluster PSK, so
	 * a rogue can't rewrite the roster (main identity); a no-PSK cluster accepts
	 * as today. The decoder ignores the trailing MAC bytes. */
	const bool mac_ok = payload != NULL &&
			    nb_elect_mac_ok(REMAPPR_PKT_ROSTER_SYNC, payload, h->len);

	if (payload != NULL && !mac_ok) {
		nb_ckey_mark_stale(); /* F7-Q7: the main may have re-keyed: ask again */
	}
	if (!mac_ok || remappr_roster_decode(payload, h->len, &snap) != 0) {
		LOG_WRN("bad/unauth ROSTER_SYNC (%u B)", h->len);
		return;
	}
	K_SPINLOCK(&nb_roster_lock) {
		/* Newest epoch wins; equal epoch = same main updating. Wrap-safe
		 * int8 window, like the election's own epoch compare. */
		if ((int8_t)(snap.epoch - nb_roster.epoch) >= 0 ||
		    nb_roster.count == 0U) {
			nb_roster = snap;
			fresh = true;
		} else {
			snap.has_cluster = false; /* a stale main's id: not adopted */
		}
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	if (fresh) {
		remappr_cluster_on_coordinator(snap.main_id);
	}
	if (snap.has_cluster) {
		const struct remappr_cluster_id peer = {
			.id = snap.cluster_id,
			.source = snap.id_source,
		};

		(void)remappr_cluster_on_peer_id(&peer, true);
	}
#endif
	(void)fresh; /* read only with the cluster runtime */
	LOG_DBG("roster: %u member(s), main 0x%04x, epoch %u",
		snap.count, snap.main_id, snap.epoch);
}

bool nb_roster_config_named(uint32_t version, uint32_t crc)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECT_MAC)
	const uint8_t *psk;
	bool named = false;

	if (!nb_cluster_psk_get(&psk)) {
		return true; /* no PSK: the wire is trusted, as for the roster */
	}
	/* The cache holds only snapshots whose MAC verified (nb_roster_handle). */
	K_SPINLOCK(&nb_roster_lock) {
		named = nb_roster.has_config && nb_roster.config_version == version &&
			nb_roster.config_crc == crc;
	}
	return named;
#else
	ARG_UNUSED(version);
	ARG_UNUSED(crc);
	return true;
#endif
}

int remappr_node_bus_roster_get(struct remappr_roster *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	K_SPINLOCK(&nb_roster_lock) {
		*out = nb_roster;
	}
	return 0;
}

int nb_roster_init(void)
{
	return remappr_node_bus_add_control_handler(REMAPPR_PKT_ROSTER_SYNC,
						    nb_roster_handle, NULL);
}
