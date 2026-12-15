/*
 * Remappr config blob — KEY_OVERRIDE table decoder (§43.5): modifier-conditioned
 * key replacement, gated by an enabled-layer bitmask. Split out of
 * keymap_decode.c; the entry point is kmd_decode_key_overrides() in
 * keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include "keymap_decode_internal.h"

/* KEY_OVERRIDE: optional table (§43.5). Wire is u16 count then fixed 8-byte
 * records: u8 trigger, u8 trigger_mods, u8 negative_mods, u8 suppressed_mods,
 * u8 replacement, u8 replacement_mods, u16 layers (enabled-layer bitmask, 0 =
 * any). The layer mask may only reference layers < num_layers. */
#define KEY_OVERRIDE_REC_LEN 8U

int kmd_decode_key_overrides(const uint8_t *buf, size_t len,
			     const struct remappr_config_pools *pools,
			     uint16_t num_layers, uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_KEY_OVERRIDE, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* key overrides are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->key_overrides_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if ((uint32_t)count * KEY_OVERRIDE_REC_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		struct remappr_key_override tmp; /* check only: no pool */
		struct remappr_key_override *ko =
			pools->key_overrides != NULL ? &pools->key_overrides[i] : &tmp;
		uint16_t layers = rd_u16(&data[off + 6U]);

		/* The layer mask must not name a layer the keymap lacks. */
		if (num_layers < 16U &&
		    (layers >> num_layers) != 0U) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}

		ko->trigger          = data[off + 0U];
		ko->trigger_mods     = data[off + 1U];
		ko->negative_mods    = data[off + 2U];
		ko->suppressed_mods  = data[off + 3U];
		ko->replacement      = data[off + 4U];
		ko->replacement_mods = data[off + 5U];
		ko->layers           = layers;
		off += KEY_OVERRIDE_REC_LEN;
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}
