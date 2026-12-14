/*
 * Remappr config blob — UPDATE table decoder: the firmware update settings a
 * config sets (firmware update plan, phase 2): the confirm window, the checks a
 * new image confirms on, and the route the keymap's bootloader action enters.
 * Pure C, bounds-checked, unit-tested on native_sim; remappr/bootloader.h
 * checks the route against the board and applies the result.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_update(const uint8_t *buf, size_t len,
				 struct remappr_update_settings *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out, 0, sizeof(*out));

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_UPDATE, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent sets nothing */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_UPDATE_SETTINGS_LEN_V1) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	out->set = data[0];
	out->confirm_s = (uint16_t)(data[1] | (data[2] << 8));
	out->checks = data[3];
	out->route = data[4];

	if (((out->set & REMAPPR_UPDATE_SET_CONFIRM_S) &&
	     (out->confirm_s < REMAPPR_UPDATE_CONFIRM_S_MIN ||
	      out->confirm_s > REMAPPR_UPDATE_CONFIRM_S_MAX)) ||
	    ((out->set & REMAPPR_UPDATE_SET_CHECKS) &&
	     (out->checks & ~REMAPPR_UPDATE_CHECKS_ALL) != 0U)) {
		memset(out, 0, sizeof(*out));
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	return REMAPPR_CONFIG_OK;
}
