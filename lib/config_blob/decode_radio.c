/*
 * Remappr config blob — RADIO table decoder: the settings a config sets on a
 * node's own 2.4 GHz link (auto-pair, input repeats, keepalive, beacon loss).
 * Decodes the optional TBL_RADIO; the layout is the 8- or 12-byte form shared
 * with the SPI link (include/remappr/radio_settings.h). Pure C, bounds-checked,
 * unit-tested on native_sim; the node applies the result.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/radio_settings.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_radio(const uint8_t *buf, size_t len,
				struct remappr_radio_settings *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out, 0, sizeof(*out));

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_RADIO, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent sets nothing */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_RADIO_SETTINGS_LEN_V1) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (!remappr_radio_settings_get(data, dlen, out)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return REMAPPR_CONFIG_OK;
}
