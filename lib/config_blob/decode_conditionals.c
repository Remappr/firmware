/*
 * Remappr config blob — CONDITIONAL table decoder (§44.3): tri-layer rules
 * (when every if-layer is active, add then_layer). Split out of keymap_decode.c;
 * the entry point is kmd_decode_conditionals() in keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include "keymap_decode_internal.h"

/* CONDITIONAL: optional tri-layer table (§44.3). Wire per conditional:
 * u8 num_if, u8 then_layer, num_if × u8 if_layer. All layer indices must be
 * < num_layers. The if-layer lists are packed into pools->conditional_if. */
int kmd_decode_conditionals(const uint8_t *buf, size_t len,
			    const struct remappr_config_pools *pools,
			    uint16_t num_layers, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t if_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_CONDITIONAL, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* conditional layers are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->conditionals_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 2U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint8_t num_if     = data[off];
		uint8_t then_layer = data[off + 1];

		off += 2U;
		if (num_if == 0U) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		if ((uint32_t)num_if > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (then_layer >= num_layers) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (if_used + num_if > pools->conditional_if_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint8_t *iflist = pools->conditionals != NULL ? &pools->conditional_if[if_used]
							      : NULL;

		for (uint8_t k = 0; k < num_if; k++) {
			uint8_t l = data[off + k];

			if (l >= num_layers) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			if (iflist != NULL) {
				iflist[k] = l;
			}
		}
		off += num_if;
		if_used = (uint16_t)(if_used + num_if);
		if (iflist == NULL) { /* check only */
			continue;
		}

		struct remappr_conditional *c = &pools->conditionals[i];

		c->if_layers  = iflist;
		c->num_if     = num_if;
		c->then_layer = then_layer;
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}
