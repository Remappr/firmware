/*
 * Remappr cluster config replication (architecture plan §19). Pure C, no
 * allocation — the fuzzable decision core the node_bus subsystem and cluster
 * simulator drive. The FULL config blob is replicated to every node so failover
 * never loses the keymap; this file owns the "do I need to pull?" decision and
 * the CONFIG_SYNC chunked-transfer protocol that performs the pull.
 *
 * The blob itself (TLV container, CRC32 header) is parsed/validated by
 * lib/config_blob; config_sync only moves bytes reliably and reassembles them.
 * The caller validates the assembled blob (remappr_config_validate) before
 * staging it into the dual-slot config store (§19 atomic activation).
 *
 * Version/hash come from the blob header (config_version monotonic u32, crc32):
 * HEARTBEAT advertises that pair, and a node seeing a newer version pulls
 * CONFIG_SYNC chunks from its upstream parent.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONFIG_SYNC_H_
#define REMAPPR_CONFIG_SYNC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/node_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- pull decision (§19) ------------------------------------------------- */

enum remappr_cfgsync_verdict {
	REMAPPR_CFGSYNC_CURRENT = 0, /* up to date — no pull */
	REMAPPR_CFGSYNC_STALE,       /* upstream has a newer version — pull */
	REMAPPR_CFGSYNC_DIVERGED,    /* same version, different CRC — pull (upstream wins) */
};

/**
 * Compare our config (config_version, crc32) against an upstream advertisement
 * (e.g. from HEARTBEAT). config_version is monotonic (§19): a higher remote
 * version is STALE-here; an equal version with a different CRC is DIVERGED;
 * otherwise CURRENT (we are at least as new).
 */
enum remappr_cfgsync_verdict
remappr_cfgsync_compare(uint32_t local_version, uint32_t local_crc,
			uint32_t remote_version, uint32_t remote_crc);

/* ---- CONFIG_SYNC payloads (CONTROL type REMAPPR_PKT_CONFIG_SYNC) ---------- *
 * Disambiguated by length: a 10-byte payload is a REQ, >= 18 bytes a CHUNK.
 *
 * REQ   (10): 0 u32 version, 4 u32 offset, 8 u16 max_len
 * CHUNK (18+): 0 u32 version, 4 u32 offset, 8 u32 total_len, 12 u32 blob_crc,
 *              16 u16 len, 18.. data
 */
#define REMAPPR_CFGSYNC_REQ_WIRE        10
#define REMAPPR_CFGSYNC_CHUNK_WIRE_MIN  18
#define REMAPPR_CFGSYNC_CHUNK_MAX_DATA  \
	(REMAPPR_CTRL_MAX_PAYLOAD - REMAPPR_CFGSYNC_CHUNK_WIRE_MIN)

struct remappr_cfgsync_req {
	uint32_t version; /* version the puller wants */
	uint32_t offset;  /* next byte offset requested */
	uint16_t max_len; /* most data bytes the puller will accept in the reply */
};

struct remappr_cfgsync_chunk {
	uint32_t version;
	uint32_t offset;
	uint32_t total_len; /* full blob length */
	uint32_t blob_crc;  /* expected CRC32 of the full blob (header.crc32 domain) */
	uint16_t len;       /* data bytes in this chunk (<= REMAPPR_CFGSYNC_CHUNK_MAX_DATA) */
	const uint8_t *data; /* points into the caller's buffer (decode) */
};

int remappr_cfgsync_req_encode(const struct remappr_cfgsync_req *r,
			       uint8_t *out, size_t out_cap);
int remappr_cfgsync_req_decode(const uint8_t *in, size_t len,
			       struct remappr_cfgsync_req *r);
int remappr_cfgsync_chunk_encode(const struct remappr_cfgsync_chunk *c,
				 uint8_t *out, size_t out_cap);
int remappr_cfgsync_chunk_decode(const uint8_t *in, size_t len,
				 struct remappr_cfgsync_chunk *c);

/* ==========================================================================
 * Receiver reassembly (puller side)
 * ========================================================================== *
 * In-order chunked transfer into a caller-provided buffer (no allocation). The
 * puller requests offset == received() repeatedly until complete, then validates
 * the assembled blob. Duplicate (already-have) chunks are idempotent; a gap
 * tells the caller to re-request from received().
 */

enum remappr_cfgsync_rx_result {
	REMAPPR_CFGSYNC_RX_OK   = 0, /* chunk stored, transfer continues */
	REMAPPR_CFGSYNC_RX_DUP  = 1, /* already had these bytes (idempotent) */
	REMAPPR_CFGSYNC_RX_GAP  = 2, /* out of order — re-request received() */
	REMAPPR_CFGSYNC_RX_DONE = 3, /* this chunk completed the blob */
	REMAPPR_CFGSYNC_RX_EINVAL  = -1,
	REMAPPR_CFGSYNC_RX_ENOSPC  = -2, /* total_len exceeds the buffer */
};

struct remappr_cfgsync_rx {
	uint8_t *buf;
	uint32_t cap;
	uint32_t version;
	uint32_t total_len;
	uint32_t blob_crc;
	uint32_t received; /* contiguous bytes held */
	bool     active;
	bool     complete;
};

/** Bind a receiver to a caller-owned reassembly buffer (@p cap bytes). */
void remappr_cfgsync_rx_init(struct remappr_cfgsync_rx *rx,
			     uint8_t *buf, uint32_t cap);

/**
 * Feed a decoded CHUNK. A new/changed version (re)starts the transfer using the
 * chunk's total_len/blob_crc. In-order data is stored; a duplicate is DUP, a
 * forward gap is GAP (re-request remappr_cfgsync_rx_received()). The final
 * in-order byte returns DONE. @return enum remappr_cfgsync_rx_result.
 */
int remappr_cfgsync_rx_feed(struct remappr_cfgsync_rx *rx,
			    const struct remappr_cfgsync_chunk *c);

/** Bytes contiguously received so far (== the next offset to request). */
uint32_t remappr_cfgsync_rx_received(const struct remappr_cfgsync_rx *rx);

/** True once the full blob is assembled (caller then validates it). */
bool remappr_cfgsync_rx_complete(const struct remappr_cfgsync_rx *rx);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONFIG_SYNC_H_ */
