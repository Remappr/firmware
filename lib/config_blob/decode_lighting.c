/*
 * TBL_LIGHTING: the lighting state each target starts in (device JSON v2 F6).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/behavior_table.h> /* REMAPPR_LIGHT_TARGET_LAST */
#include <remappr/rgb.h>            /* REMAPPR_RGB_EFFECT_COUNT */

int remappr_config_decode_lighting(const uint8_t *buf, size_t len,
				   struct remappr_lighting_default *out, uint8_t cap,
				   uint8_t *count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*count = 0U;
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LIGHTING, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != 1U) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 1U || dlen < 1U + (uint32_t)data[0] * REMAPPR_LIGHTING_ENTRY_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint8_t i = 0; i < data[0]; i++) {
		const uint8_t *e = &data[1U + i * REMAPPR_LIGHTING_ENTRY_LEN];

		if (e[0] > REMAPPR_LIGHT_TARGET_LAST || e[1] >= REMAPPR_RGB_EFFECT_COUNT ||
		    *count >= cap) {
			continue; /* a newer firmware's target or effect */
		}
		out[(*count)++] = (struct remappr_lighting_default){
			.target = e[0], .effect = e[1], .hue = e[2],
			.sat = e[3], .val = e[4], .speed = e[5],
		};
	}
	return REMAPPR_CONFIG_OK;
}
