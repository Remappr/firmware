/*
 * Seed config blob builder — see seed_config.h. Emits the little-endian RMBC
 * wire layout from lib/config_blob (20-byte header + length-prefixed tables).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "seed_config.h"

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

/* header(20) + LAYER table hdr(8) + LAYER payload(8) = 36 bytes. */
#define SEED_BLOB_LEN 36U

size_t seed_config_build(uint8_t *buf, size_t cap, uint32_t config_version)
{
	if (cap < SEED_BLOB_LEN) {
		return 0;
	}

	uint8_t *body = &buf[REMAPPR_BLOB_HEADER_LEN];
	uint32_t off = 0;

	/* LAYER table (id=1, ver=1): num_layers, num_positions, default_term_ms,
	 * release_debounce_ms — the §20 defaults block. */
	wr_u16(&body[off], REMAPPR_TBL_LAYER);   off += 2;
	wr_u16(&body[off], 1);                   off += 2; /* table version */
	wr_u32(&body[off], 8);                   off += 4; /* payload length */
	wr_u16(&body[off], 2);                   off += 2; /* num_layers */
	wr_u16(&body[off], 8);                   off += 2; /* num_positions */
	wr_u16(&body[off], 200);                 off += 2; /* default_term_ms */
	wr_u16(&body[off], 5);                   off += 2; /* release_debounce_ms */

	uint32_t body_len = off;

	/* Header: magic, schema_version, min_reader_version, config_version,
	 * body_len, crc32(body). */
	wr_u32(&buf[0], REMAPPR_BLOB_MAGIC);
	wr_u16(&buf[4], 1);                       /* schema_version */
	wr_u16(&buf[6], REMAPPR_BLOB_READER_VERSION);
	wr_u32(&buf[8], config_version);
	wr_u32(&buf[12], body_len);
	wr_u32(&buf[16], remappr_crc32(body, body_len));

	return REMAPPR_BLOB_HEADER_LEN + body_len;
}
