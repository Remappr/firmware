/*
 * Remappr config blob — ENCODER table decoder (§4a): rotary-encoder detent
 * (cw/ccw) and press bindings that fire an output behavior. Split out of
 * keymap_decode.c; the entry point is kmd_decode_encoders() in
 * keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include "keymap_decode_internal.h"

/* Resolve one wire behavior index against the decoded BEHAVIOR pool. The wire
 * sentinel REMAPPR_ENCODER_BH_NONE (0xFFFF, = REMAPPR_SLIDER_BH_NONE) leaves the output a zero-initialized
 * REMAPPR_BH_NONE no-op (that direction/press is unbound); any other index is
 * bounds-checked and its resolved behavior copied in (like combos/leaders). */
int kmd_resolve_output(const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint16_t idx,
		       struct remappr_behavior *out)
{
	if (idx == REMAPPR_ENCODER_BH_NONE) {
		*out = (struct remappr_behavior){0}; /* REMAPPR_BH_NONE */
		return REMAPPR_CONFIG_OK;
	}
	if (idx >= num_behaviors) {
		return REMAPPR_CONFIG_ERR_REFERENCE;
	}
	if (pools->behaviors != NULL) { /* NULL: check only */
		*out = pools->behaviors[idx];
	}
	return REMAPPR_CONFIG_OK;
}

/* ENCODER: optional table (§4a). Wire is u16 count then per encoder (8 bytes):
 * u8 encoder_index, u8 layer, u16 cw_bh, u16 ccw_bh, u16 press_bh. Each behavior
 * index references the decoded BEHAVIOR table; 0xFFFF binds nothing. */
int kmd_decode_encoders(const uint8_t *buf, size_t len,
			const struct remappr_config_pools *pools,
			uint16_t num_behaviors, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_ENCODER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* encoders are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->encoders_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 8U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}

		struct remappr_encoder tmp; /* check only: no pool */
		struct remappr_encoder *enc =
			pools->encoders != NULL ? &pools->encoders[i] : &tmp;
		int rc;

		enc->encoder_index = data[off];
		enc->layer         = data[off + 1];

		rc = kmd_resolve_output(pools, num_behaviors, rd_u16(&data[off + 2]),
				 &enc->cw);
		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
		rc = kmd_resolve_output(pools, num_behaviors, rd_u16(&data[off + 4]),
				 &enc->ccw);
		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
		rc = kmd_resolve_output(pools, num_behaviors, rd_u16(&data[off + 6]),
				 &enc->press);
		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}

		off += 8U;
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

int remappr_config_encoders_check(const uint8_t *buf, size_t len, uint16_t encoder_count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_ENCODER, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* encoders are optional */
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint16_t count = rd_u16(&data[0]);

	if ((uint32_t)count * 8U > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint16_t i = 0; i < count; i++) {
		if (data[2U + (uint32_t)i * 8U] >= encoder_count) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	return REMAPPR_CONFIG_OK;
}
