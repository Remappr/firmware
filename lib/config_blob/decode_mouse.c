/*
 * Remappr config blob — MOUSE table decoder (§4b): pointer/mouse-node settings
 * (sensor CPI + pointer acceleration curve; from table version 2 also the axis
 * inverts and swap, the scroll divisor and the button map) a config declares
 * for the pointing device. Decodes the optional TBL_MOUSE table (layout
 * documented in include/remappr/config_blob.h) into a remappr_mouse_config the
 * pointer driver applies locally. Pure C, fully bounds-checked — the §21 final
 * gate, unit-tested and fuzzed on native_sim alongside the codec. Mirrors
 * rgb_decode.c: a standalone table consumed outside the behavior engine.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

#define TBL_VERSION_MIN 1U
#define TBL_VERSION_MAX 2U

/* What a version-1 (or absent) table means for the version-2 fields. */
static void v2_identity(struct remappr_mouse_config *cfg)
{
	cfg->flags = 0U;
	cfg->scroll_divisor = 0U;
	for (uint8_t i = 0; i < REMAPPR_MOUSE_BUTTONS; i++) {
		cfg->button_map[i] = i;
	}
}

/* The version-2 tail after the accel points: scroll divisor, reserved byte,
 * button map. Every map entry is a button index or "drop". */
static int decode_v2_tail(const uint8_t *tail, struct remappr_mouse_config *cfg)
{
	if (tail[0] > REMAPPR_MOUSE_SCROLL_DIV_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	for (uint8_t i = 0; i < REMAPPR_MOUSE_BUTTONS; i++) {
		uint8_t to = tail[2U + i];

		if (to > REMAPPR_MOUSE_BUTTON_MAX && to != REMAPPR_MOUSE_BUTTON_OFF) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		cfg->button_map[i] = to;
	}
	cfg->scroll_divisor = tail[0];
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_mouse(const uint8_t *buf, size_t len,
				struct remappr_mouse_accel_point *accel,
				uint32_t accel_cap,
				struct remappr_mouse_config *out_cfg)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out_cfg, 0, sizeof(*out_cfg));
	v2_identity(out_cfg);

	/* Pointer settings are optional: an absent table keeps built-in defaults. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_MOUSE, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver < TBL_VERSION_MIN || ver > TBL_VERSION_MAX) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_MOUSE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint16_t cpi     = rd_u16(&data[0]);
	uint16_t timeout = rd_u16(&data[2]);
	uint8_t  count   = data[4];
	uint8_t  flags   = data[5];
	uint32_t pts_len = (uint32_t)count * 4U;
	uint32_t tail_len = (ver >= 2U) ? REMAPPR_MOUSE_TBL_V2_TAIL_LEN : 0U;

	/* Acceleration points (and the v2 tail) must fit the table frame, and the
	 * points the caller pool. */
	if (pts_len + tail_len > dlen - REMAPPR_MOUSE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > accel_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (ver >= 2U) {
		int rc = decode_v2_tail(&data[REMAPPR_MOUSE_TBL_HDR_LEN + pts_len],
					out_cfg);

		if (rc != REMAPPR_CONFIG_OK) {
			v2_identity(out_cfg);
			return rc;
		}
		/* Unknown flag bits are a newer firmware's; ignore them. */
		out_cfg->flags = flags & REMAPPR_MOUSE_FLAGS_KNOWN;
	}

	const uint8_t *pts = &data[REMAPPR_MOUSE_TBL_HDR_LEN];

	for (uint8_t i = 0; i < count; i++) {
		accel[i].speed_in  = rd_u16(&pts[i * 4U]);
		accel[i].mult_x100 = rd_u16(&pts[i * 4U + 2U]);
	}

	out_cfg->cpi                   = cpi;
	out_cfg->auto_layer_timeout_ms = timeout;
	out_cfg->accel_point_count     = count;
	out_cfg->accel                 = count > 0U ? accel : NULL;
	return REMAPPR_CONFIG_OK;
}
