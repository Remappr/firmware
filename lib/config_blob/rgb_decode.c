/*
 * Remappr config blob — per-key RGB map decoder (§7 per-key RGB, M12.5). Decodes
 * the optional TBL_RGB table (layout documented in include/remappr/config_blob.h)
 * into a remappr_rgb_keymap the LED driver renders locally. Pure C, fully
 * bounds-checked — the §21 final gate, unit-tested and fuzzed on native_sim.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int remappr_config_decode_rgb(const uint8_t *buf, size_t len,
			      struct remappr_rgb *colors, uint32_t colors_cap,
			      struct remappr_rgb_keymap *out_map)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out_map, 0, sizeof(*out_map));

	/* Per-key RGB is optional: an absent table means "effects only". */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_RGB, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_RGB_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint8_t  mode          = data[0];
	uint8_t  flags         = data[1];
	uint8_t  num_layers    = data[2];
	uint16_t num_positions = rd_u16(&data[4]);

	if (mode == REMAPPR_RGB_MODE_DISABLED) {
		return REMAPPR_CONFIG_OK; /* present but off — leave map empty */
	}
	if (mode != REMAPPR_RGB_MODE_PER_KEY) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (num_layers == 0U || num_positions == 0U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint32_t num_cells = (uint32_t)num_layers * num_positions;

	/* Cell bytes must fit the table frame and the caller's pool. */
	if (num_cells * 3U > dlen - REMAPPR_RGB_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (num_cells > colors_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	const uint8_t *cells = &data[REMAPPR_RGB_TBL_HDR_LEN];

	for (uint32_t i = 0; i < num_cells; i++) {
		colors[i].r = cells[i * 3U];
		colors[i].g = cells[i * 3U + 1U];
		colors[i].b = cells[i * 3U + 2U];
	}

	out_map->colors = colors;
	out_map->num_layers = num_layers;
	out_map->num_positions = num_positions;
	out_map->per_layer = (flags & REMAPPR_RGB_TBL_FLAG_PER_LAYER) != 0U;
	return REMAPPR_CONFIG_OK;
}
