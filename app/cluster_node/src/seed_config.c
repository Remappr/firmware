/*
 * Seed config blob builder — see seed_config.h. Emits the little-endian RMBC
 * wire layout from lib/config_blob (20-byte header + length-prefixed tables).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "seed_config.h"

#include <remappr/config_blob.h>

/* header(20) + LAYER table hdr(8) + LAYER payload(8) = 36 bytes. */
#define SEED_BLOB_LEN 36U

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)((v >> 24) & 0xFF);
}

size_t seed_config_build(uint8_t *buf, size_t cap, uint32_t config_version)
{
	if (cap < SEED_BLOB_LEN) {
		return 0;
	}

	uint8_t *body = &buf[REMAPPR_BLOB_HEADER_LEN];
	uint32_t off = 0;

	/* LAYER table (id=1, ver=1): num_layers, num_positions, default_term_ms,
	 * release_debounce_ms — the §20 defaults block. */
	put16(&body[off], REMAPPR_TBL_LAYER);   off += 2;
	put16(&body[off], 1);                   off += 2; /* table version */
	put32(&body[off], 8);                   off += 4; /* payload length */
	put16(&body[off], 2);                   off += 2; /* num_layers */
	put16(&body[off], 8);                   off += 2; /* num_positions */
	put16(&body[off], 200);                 off += 2; /* default_term_ms */
	put16(&body[off], 5);                   off += 2; /* release_debounce_ms */

	uint32_t body_len = off;

	/* Header: magic, schema_version, min_reader_version, config_version,
	 * body_len, crc32(body). */
	put32(&buf[0], REMAPPR_BLOB_MAGIC);
	put16(&buf[4], 1);                       /* schema_version */
	put16(&buf[6], REMAPPR_BLOB_READER_VERSION);
	put32(&buf[8], config_version);
	put32(&buf[12], body_len);
	put32(&buf[16], remappr_crc32(body, body_len));

	return REMAPPR_BLOB_HEADER_LEN + body_len;
}
