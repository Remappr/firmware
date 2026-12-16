/*
 * Remappr config blob — LEADER table decoder (§43.5): leader-key usage sequences
 * that fire an output behavior. Split out of keymap_decode.c; the entry point is
 * kmd_decode_leaders() in keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>
#include <remappr/behavior.h> /* REMAPPR_BEHAVIOR_LEADER_MAX */

#include "keymap_decode_internal.h"

/* LEADER: optional table (§43.5). Wire is u16 count then per sequence:
 * u8 num_usages, u8 _pad, u16 output_behavior_index, num_usages × u8 usage.
 * The output index references the decoded BEHAVIOR table (like combos); the
 * usage lists are packed into pools->leader_usages. */
int kmd_decode_leaders(const uint8_t *buf, size_t len,
		       const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t u_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LEADER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* leader sequences are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->leaders_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 4U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint8_t  num_usages = data[off];
		uint16_t out_idx     = rd_u16(&data[off + 2]);

		off += 4U;
		if (num_usages == 0U ||
		    num_usages > REMAPPR_BEHAVIOR_LEADER_MAX) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if ((uint32_t)num_usages > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (out_idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (u_used + num_usages > pools->leader_usages_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		if (pools->leaders == NULL) { /* check only */
			off += num_usages;
			u_used = (uint16_t)(u_used + num_usages);
			continue;
		}

		uint8_t *ulist = &pools->leader_usages[u_used];

		for (uint8_t k = 0; k < num_usages; k++) {
			ulist[k] = data[off + k];
		}
		off += num_usages;
		u_used = (uint16_t)(u_used + num_usages);

		struct remappr_leader_seq *s = &pools->leaders[i];

		s->usages     = ulist;
		s->num_usages = num_usages;
		s->output     = pools->behaviors[out_idx];
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}
