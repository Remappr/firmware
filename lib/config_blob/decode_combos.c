/*
 * Remappr config blob — COMBO table decoder (§43): a chord of positions -> an
 * output behavior, with a timeout and per-combo position list. Split out of
 * keymap_decode.c; the entry point is kmd_decode_combos() in
 * keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>
#include <remappr/behavior.h> /* REMAPPR_BEHAVIOR_COMBO_KEYS */

#include <string.h>

#include "keymap_decode_internal.h"

int kmd_decode_combos(const uint8_t *buf, size_t len,
		      const struct remappr_config_pools *pools,
		      uint16_t num_behaviors, uint16_t num_positions,
		      const bool *direct, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t pos_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_COMBO, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* combos are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->combos_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 8U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t np      = rd_u16(&data[off]);
		uint16_t timeout = rd_u16(&data[off + 2]);
		uint8_t  layer   = data[off + 4];
		uint16_t out_idx = rd_u16(&data[off + 6]);

		off += 8U;
		if ((uint32_t)np * 2U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		/* A combo can only form while all its keys fit the engine's
		 * capture (REMAPPR_BEHAVIOR_COMBO_KEYS); a wider (or empty) one
		 * could never fire — refuse it like the leader-length bound. */
		if (np == 0U || np > REMAPPR_BEHAVIOR_COMBO_KEYS) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if (out_idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (pos_used + np > pools->combo_positions_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint16_t *plist = pools->combos != NULL ? &pools->combo_positions[pos_used] : NULL;

		for (uint16_t k = 0; k < np; k++) {
			uint16_t p = rd_u16(&data[off + (uint32_t)k * 2U]);

			if (p >= num_positions || (direct != NULL && direct[p])) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			if (plist != NULL) {
				plist[k] = p;
			}
		}
		off += (uint32_t)np * 2U;
		pos_used = (uint16_t)(pos_used + np);
		if (plist == NULL) { /* check only */
			continue;
		}

		struct remappr_combo *c = &pools->combos[i];

		memset(c, 0, sizeof(*c));
		c->positions     = plist;
		c->num_positions = (uint8_t)np;
		c->timeout_ms    = timeout;
		c->layer         = layer;
		c->output        = pools->behaviors[out_idx];
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}
