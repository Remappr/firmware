/*
 * Remappr node-bus — §19 cluster config-replication exchange.
 *
 * Split from node_bus.c for navigability (see node_bus_internal.h). The config
 * identity + dual-slot RAM store + puller reassembly buffer live in the core TU;
 * this file is the on-wire CONFIG_SYNC exchange that drives them: the puller's
 * REQ/CHUNK loop (pull-if-behind, feed, validate + stage) and the source side's
 * single-CHUNK answer. Compiled only when CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC is
 * set.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/config_store.h>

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
	int n;

	if (remappr_cfgsync_req_decode(payload, len, &req) != REMAPPR_NP_OK) {
		return;
	}
	if (remappr_config_store_active(&nb_store, &blob, &blob_len) !=
	    REMAPPR_STORE_OK) {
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
	chunk.data = blob + req.offset;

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
	if (nb_cfg_bad_valid && version == nb_cfg_bad_version &&
	    crc == nb_cfg_bad_crc) {
		return; /* already pulled this exact blob and could not adopt it */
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
		int rc = remappr_config_store_stage_begin(&nb_store);

		nb_pulling = false;
		if (rc == REMAPPR_STORE_OK) {
			rc = remappr_config_store_stage_write(&nb_store,
							      nb_cfg_reasm, total);
		}
		if (rc == REMAPPR_STORE_OK) {
			rc = remappr_config_store_commit(&nb_store);
		}
		if (rc == REMAPPR_STORE_OK) {
			nb_cfg_refresh_ident();
			LOG_INF("%s: config updated -> v%u crc 0x%08x", p->name,
				nb_cfg_version, nb_cfg_crc);
		} else {
			(void)remappr_config_store_rollback(&nb_store);
			LOG_WRN("%s: config stage failed (%d) — keeping current",
				p->name, rc);
			if (rc != REMAPPR_STORE_ERR_IO) {
				/* Invalid, or a version the store will never take:
				 * pulling the same blob again would fail the same way. */
				nb_cfg_mark_bad(chunk.version, chunk.blob_crc);
			}
		}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
		/* §N5a: the commit above stalled the node_bus thread (flash erase),
		 * so every READY port now looks silent. Refresh the rx stamps so our
		 * own stall is not mistaken for a coordinator departure → degrade. */
		nb_refresh_rx_all();
#endif
		break;
	}
	default: /* RX_EINVAL / RX_ENOSPC */
		nb_pulling = false;
		LOG_WRN("%s: config reassembly error (%d)", p->name, r);
		if (r == REMAPPR_CFGSYNC_RX_ENOSPC) {
			/* Larger than this node can hold — permanently, for this blob. */
			nb_cfg_mark_bad(chunk.version, chunk.blob_crc);
		}
		break;
	}
}
