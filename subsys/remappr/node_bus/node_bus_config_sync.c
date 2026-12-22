/*
 * Remappr node-bus — §19 cluster config-replication exchange.
 *
 * Split from node_bus.c for navigability (see node_bus_internal.h). The config
 * identity + config source + puller reassembly buffer live in the core TU; this
 * file is the on-wire CONFIG_SYNC exchange that drives them: the puller's
 * REQ/CHUNK loop (pull-if-behind, feed, hand to the source) and the source
 * side's single-CHUNK answer. Compiled only when
 * CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC is set.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>

#include <remappr/config_blob.h>
#include <remappr/config_store.h>
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#endif

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* ---- config replication exchange (§19) ----------------------------------- *
 * CONFIG_SYNC is disambiguated by payload length: a 10-byte payload is a REQ
 * (puller->source), an 18+-byte payload a CHUNK (source->puller). The puller
 * requests offset == received() until the blob is whole, validates + stages it
 * into the dual-slot store, then advertises the new (version, crc).
 *
 * CONTROL frames are not ACKed, so the puller re-requests on its own: each parent
 * HEARTBEAT during a pull that made no progress since the previous one re-sends
 * the REQ for received(). A blob it pulled but could not adopt (it fails
 * validation, or the store refuses its version — e.g. a parent DIVERGED at the
 * same version, which the monotonic store never accepts) is latched, and that
 * exact (version, crc) is not pulled again until the parent advertises another. */

/* The identity being pulled, and the received() mark at the last parent heartbeat
 * (no progress between two heartbeats = a lost REQ or CHUNK). */
static uint32_t nb_pull_version;
static uint32_t nb_pull_crc;
static uint32_t nb_pull_mark;

/* The last identity this node failed to adopt. */
static bool     nb_cfg_bad_valid;
static uint32_t nb_cfg_bad_version;
static uint32_t nb_cfg_bad_crc;

static void nb_cfg_mark_bad(uint32_t version, uint32_t crc)
{
	nb_cfg_bad_valid = true;
	nb_cfg_bad_version = version;
	nb_cfg_bad_crc = crc;
}

/* The identity last refused for another firmware major (told once). */
static bool     nb_major_told;
static uint32_t nb_told_version;
static uint32_t nb_told_crc;

/* The blob handed to the source with -EINPROGRESS (no pull until it answers). */
static bool     nb_adopting;
static uint32_t nb_adopt_version;
static uint32_t nb_adopt_crc;

static uint16_t nb_adopt_positions; /* its sender's key count */

uint16_t remappr_node_bus_config_src_positions(void)
{
	return nb_adopt_positions;
}

/* §5.5: this node keeps its own config; the app hears why. */
static void nb_cfg_refused(uint32_t version, uint32_t crc, int reason)
{
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	remappr_cluster_on_config_refused(version, crc, (uint8_t)reason);
#else
	LOG_WRN("config v%u refused (reason %d)", version, reason);
#endif
}

/* §5.9: coordinated mode, and so the coordinator's config, needs the same
 * firmware major. Unknown (no tail yet) does not block. */
static bool nb_cfg_major_ok(void)
{
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	return remappr_cluster_coordinator_major_ok();
#else
	return true;
#endif
}

static void nb_cfg_send_req(struct nb_port *p, uint32_t version)
{
	struct remappr_cfgsync_req req = {
		.version = version,
		.offset = remappr_cfgsync_rx_received(&nb_rx),
		.max_len = REMAPPR_CFGSYNC_CHUNK_MAX_DATA,
	};
	uint8_t payload[REMAPPR_CFGSYNC_REQ_WIRE];
	int n = remappr_cfgsync_req_encode(&req, payload, sizeof(payload));

	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_CONFIG_SYNC, NB_MY_NODE_ID,
				payload, (uint16_t)n);
	}
}

/* Source side: answer a puller's REQ with one CHUNK of our active blob. */
void nb_cfg_serve_req(struct nb_port *p, const uint8_t *payload,
		      uint16_t len)
{
	struct remappr_cfgsync_req req;
	const uint8_t *blob;
	size_t blob_len;
	uint32_t avail;
	struct remappr_cfgsync_chunk chunk;
	uint8_t out[REMAPPR_CTRL_MAX_PAYLOAD];
	uint8_t data[REMAPPR_CFGSYNC_CHUNK_MAX_DATA];
	int n;

	if (remappr_cfgsync_req_decode(payload, len, &req) != REMAPPR_NP_OK) {
		return;
	}
	if (nb_cfg_src == NULL || nb_cfg_src->active(&blob, &blob_len) != 0) {
		return; /* nothing to serve */
	}
	if (req.offset >= blob_len) {
		return; /* puller already has the whole blob */
	}
	avail = (uint32_t)blob_len - req.offset;
	chunk.version = nb_cfg_version;
	chunk.offset = req.offset;
	chunk.total_len = (uint32_t)blob_len;
	chunk.blob_crc = nb_cfg_crc;
	chunk.len = (uint16_t)MIN(avail, (uint32_t)MIN(req.max_len,
				  REMAPPR_CFGSYNC_CHUNK_MAX_DATA));
	/* F7: never the cluster key, on any link: its bytes go as zeros and the
	 * header carries the identity (the CRC of that blanked view), so the
	 * puller's check holds. Each member keeps its own key (nb_cfg_on_chunk). */
	memcpy(data, blob + req.offset, chunk.len);
	remappr_config_redact_cluster_psk(blob, blob_len, req.offset, data, chunk.len);
	for (uint32_t i = 0; i < 4U; i++) {
		const uint32_t a = 16U + i; /* header CRC */

		if (a >= req.offset && a < req.offset + chunk.len) {
			data[a - req.offset] = (uint8_t)(nb_cfg_crc >> (8U * i));
		}
	}
	chunk.data = data;

	n = remappr_cfgsync_chunk_encode(&chunk, out, sizeof(out));
	if (n > 0) {
		nb_send_control(p, REMAPPR_PKT_CONFIG_SYNC, p->join.short_id,
				out, (uint16_t)n);
	}
}

/* Puller side: a HEARTBEAT advertised the parent's config — pull if we are
 * behind. Idempotent while a pull is already running. */
void nb_cfg_on_parent_ident(struct nb_port *p, uint32_t version,
			    uint32_t crc)
{
	enum remappr_cfgsync_verdict v =
		remappr_cfgsync_compare(nb_cfg_version, nb_cfg_crc, version, crc);

	if (v == REMAPPR_CFGSYNC_CURRENT) {
		nb_pulling = false; /* caught up (or overtaken) — nothing to pull */
		return;
	}
	if (nb_adopting || (nb_cfg_bad_valid && version == nb_cfg_bad_version &&
			    crc == nb_cfg_bad_crc)) {
		return; /* being adopted, or already pulled and refused */
	}
	if (!nb_cfg_major_ok()) {
		/* Refused without a pull, told once per identity. Not latched: a
		 * parent updated to our major may still serve this same config. */
		if (!nb_major_told || version != nb_told_version || crc != nb_told_crc) {
			nb_major_told = true;
			nb_told_version = version;
			nb_told_crc = crc;
			nb_cfg_refused(version, crc, REMAPPR_CLUSTER_REFUSE_MAJOR);
		}
		return;
	}
	nb_major_told = false;
	if (!nb_roster_config_named(version, crc)) {
		return; /* a PSK cluster: wait for the MAC'd roster to name it */
	}
	if (nb_pulling && version == nb_pull_version && crc == nb_pull_crc) {
		uint32_t got = remappr_cfgsync_rx_received(&nb_rx);

		if (got == nb_pull_mark) {
			LOG_DBG("%s: config pull stalled at %u — re-requesting",
				p->name, got);
			nb_cfg_send_req(p, version);
		}
		nb_pull_mark = got;
		return;
	}
	/* Start (or restart, for a parent identity that changed mid-pull). */
	nb_pulling = true;
	nb_pull_version = version;
	nb_pull_crc = crc;
	nb_pull_mark = 0U;
	remappr_cfgsync_rx_init(&nb_rx, nb_cfg_reasm, NB_CFG_MAX);
	LOG_INF("%s: config stale (have v%u, parent v%u) — pulling", p->name,
		nb_cfg_version, version);
	nb_cfg_send_req(p, version);
}

/* Puller side: a CHUNK arrived. Feed it; on completion validate + stage into
 * the dual-slot store and adopt the new identity, else re-request the gap. */
void nb_cfg_on_chunk(struct nb_port *p, const uint8_t *payload,
		     uint16_t len)
{
	struct remappr_cfgsync_chunk chunk;
	int r;

	if (!nb_pulling ||
	    remappr_cfgsync_chunk_decode(payload, len, &chunk) != REMAPPR_NP_OK) {
		return;
	}
	r = remappr_cfgsync_rx_feed(&nb_rx, &chunk);
	switch (r) {
	case REMAPPR_CFGSYNC_RX_OK:
	case REMAPPR_CFGSYNC_RX_GAP:
		nb_cfg_send_req(p, chunk.version); /* request received()..  */
		break;
	case REMAPPR_CFGSYNC_RX_DUP:
		/* A late copy (e.g. answering a stall re-request): the REQ for
		 * received() is already out — re-requesting would double the
		 * stream for the rest of the pull. */
		break;
	case REMAPPR_CFGSYNC_RX_DONE: {
		uint32_t total = remappr_cfgsync_rx_received(&nb_rx);
		struct remappr_blob_header hdr;

		nb_pulling = false;
		if (remappr_blob_validate(nb_cfg_reasm, total, &hdr) != REMAPPR_CONFIG_OK ||
		    hdr.crc32 != chunk.blob_crc) {
			/* Damaged on the way (or served mid-commit): not this node's
			 * verdict, so no CONFIG_REFUSED; latched like any bad blob. */
			LOG_WRN("%s: pulled config v%u failed its CRC", p->name, chunk.version);
			nb_cfg_mark_bad(chunk.version, chunk.blob_crc);
			break;
		}

		/* F7: the key came blanked; keep ours (a node with none stays keyless
		 * until it is given one: app push, CLUSTER_KEY, or the wired exchange). */
		const uint8_t *own;
		size_t own_len;

		if (nb_cfg_src != NULL && nb_cfg_src->active(&own, &own_len) == 0) {
			remappr_config_splice_cluster_psk(nb_cfg_reasm, total, own, own_len);
		}

		nb_adopt_positions = p->peer_positions;

		int rc = (nb_cfg_src != NULL) ? nb_cfg_src->adopt(nb_cfg_reasm, total)
					      : -REMAPPR_CLUSTER_REFUSE_STORE;

		nb_adopt_version = chunk.version;
		nb_adopt_crc = chunk.blob_crc;
		if (rc == -EINPROGRESS) {
			nb_adopting = true; /* the source answers on its own thread */
			break;
		}
		nb_cfg_adopt_done(rc);
		break;
	}
	default: /* RX_EINVAL / RX_ENOSPC */
		nb_pulling = false;
		LOG_WRN("%s: config reassembly error (%d)", p->name, r);
		if (r == REMAPPR_CFGSYNC_RX_ENOSPC) {
			/* Larger than this node can hold — permanently, for this blob. */
			nb_cfg_mark_bad(chunk.version, chunk.blob_crc);
			nb_cfg_refused(chunk.version, chunk.blob_crc,
				       REMAPPR_CLUSTER_REFUSE_SIZE);
		}
		break;
	}
}

void nb_cfg_adopt_done(int rc)
{
	nb_adopting = false;
	if (rc == 0) {
		LOG_INF("config updated -> v%u crc 0x%08x", nb_adopt_version, nb_adopt_crc);
	} else {
		/* Invalid here, or a version the store will never take: pulling the
		 * same blob again would fail the same way. */
		nb_cfg_mark_bad(nb_adopt_version, nb_adopt_crc);
		nb_cfg_refused(nb_adopt_version, nb_adopt_crc, -rc);
	}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
	/* §N5a: the commit stalled flash (and maybe this thread), so every READY
	 * port may look silent. Refresh the rx stamps so our own stall is not
	 * mistaken for a coordinator departure → degrade. */
	nb_refresh_rx_all();
#endif
}
