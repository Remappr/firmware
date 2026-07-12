/*
 * Remappr config blob — MOUSE table decoder (§4b): pointer/mouse-node settings
 * (sensor CPI + pointer acceleration curve) a config declares for the pointing
 * device. Decodes the optional TBL_MOUSE table (layout documented in
 * include/remappr/config_blob.h) into a remappr_mouse_config the pointer driver
 * applies locally. Pure C, fully bounds-checked — the §21 final gate,
 * unit-tested and fuzzed on native_sim alongside the codec. Mirrors
 * rgb_decode.c: a standalone table consumed outside the behavior engine.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_mouse(const uint8_t *buf, size_t len,
				struct remappr_mouse_accel_point *accel,
				uint32_t accel_cap,
				struct remappr_mouse_config *out_cfg)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out_cfg, 0, sizeof(*out_cfg));

	/* Pointer settings are optional: an absent table keeps built-in defaults. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_MOUSE, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_MOUSE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint16_t cpi     = rd_u16(&data[0]);
	uint16_t timeout = rd_u16(&data[2]);
	uint8_t  count   = data[4];
	uint8_t  flags   = data[5];

	/* Acceleration points must fit both the table frame and the caller pool. */
	if ((uint32_t)count * 4U > dlen - REMAPPR_MOUSE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > accel_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	const uint8_t *pts = &data[REMAPPR_MOUSE_TBL_HDR_LEN];

	for (uint8_t i = 0; i < count; i++) {
		accel[i].speed_in  = rd_u16(&pts[i * 4U]);
		accel[i].mult_x100 = rd_u16(&pts[i * 4U + 2U]);
	}

	out_cfg->cpi                   = cpi;
	out_cfg->auto_layer_timeout_ms = timeout;
	out_cfg->flags                 = flags;
	out_cfg->accel_point_count     = count;
	out_cfg->accel                 = count > 0U ? accel : NULL;
	return REMAPPR_CONFIG_OK;
}
