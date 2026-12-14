/*
 * Remappr config blob — POWER table decoder: the idle / sleep / off timeouts a
 * config sets (sleep-wake design). Decodes the optional TBL_POWER; the layout
 * is the 16-byte form in lib/power/include/remappr/power.h. Pure C, bounds-checked,
 * unit-tested on native_sim; the power service applies the result.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/power.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_power(const uint8_t *buf, size_t len,
				struct remappr_power_settings *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out, 0, sizeof(*out));

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_POWER, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent sets nothing */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_POWER_SETTINGS_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (!remappr_power_settings_get(data, out)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return REMAPPR_CONFIG_OK;
}
