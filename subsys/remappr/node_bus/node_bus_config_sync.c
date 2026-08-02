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
 * into the dual-slot store, then advertises the new (version, crc) so its
 * parent's join FSM converges to READY. */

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

	if (v == REMAPPR_CFGSYNC_CURRENT || nb_pulling) {
		return;
	}
	nb_pulling = true;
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
	case REMAPPR_CFGSYNC_RX_DUP:
	case REMAPPR_CFGSYNC_RX_GAP:
		nb_cfg_send_req(p, chunk.version); /* request received()..  */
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
		break;
	}
}
