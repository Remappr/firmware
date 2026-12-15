/*
 * Remappr config blob — POSHOLD table decoder (§28): positional hold-trigger
 * lists patched onto BEHAVIOR records in place (so the binding copy carries them
 * into each cell). Split out of keymap_decode.c; the entry point is
 * kmd_decode_poshold() in keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include "keymap_decode_internal.h"

/* POSHOLD: optional positional hold-trigger table (§28). Wire is u16 count then
 * per entry: u16 behavior_index, u8 num_positions, u8 _pad, num_positions × u16
 * position. Sets the trigger_positions list on the referenced BEHAVIOR record
 * so the binding copy in decode_keymap() carries it into the cell; positions
 * are packed into pools->trigger_positions and each must be < num_positions.
 * Absent table (or a behavior not named here) leaves trigger_positions = NULL,
 * i.e. no positional gating — the prior behavior. */
int kmd_decode_poshold(const uint8_t *buf, size_t len,
		       const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint16_t num_positions)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t pos_used = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_POSHOLD, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* positional hold lists are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 4U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t bidx = rd_u16(&data[off]);
		uint8_t  np   = data[off + 2];

		off += 4U;
		if (bidx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (np == 0U) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if ((uint32_t)np * 2U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (pos_used + np > pools->trigger_positions_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint16_t *plist = pools->trigger_positions != NULL
					  ? &pools->trigger_positions[pos_used] : NULL;

		for (uint8_t k = 0; k < np; k++) {
			uint16_t p = rd_u16(&data[off + (uint32_t)k * 2U]);

			if (p >= num_positions) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			if (plist != NULL) {
				plist[k] = p;
			}
		}
		off += (uint32_t)np * 2U;
		pos_used = (uint16_t)(pos_used + np);
		if (plist == NULL || pools->behaviors == NULL) { /* check only */
			continue;
		}

		pools->behaviors[bidx].trigger_positions = plist;
		pools->behaviors[bidx].num_trigger_positions = np;
	}

	return REMAPPR_CONFIG_OK;
}
