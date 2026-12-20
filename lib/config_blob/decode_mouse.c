/*
 * Remappr config blob — MOUSE table decoder (§4b): pointer/mouse-node settings
 * (sensor CPI + pointer acceleration curve; from table version 2 also the axis
 * inverts and swap, the scroll divisor and the button map; from version 3 the
 * DPI stages, input-layout plan §3) a config declares
 * for the pointing device. Decodes the optional TBL_MOUSE table (layout
 * documented in lib/config_blob/include/remappr/config_blob.h) into a remappr_mouse_config the
 * pointer driver applies locally. Pure C, fully bounds-checked — the §21 final
 * gate, unit-tested and fuzzed on native_sim alongside the codec. Mirrors
 * rgb_decode.c: a standalone table consumed outside the behavior engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

#define TBL_VERSION_MIN 1U
#define TBL_VERSION_MAX 4U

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

/* The version-3 tail after the v2 one: the DPI stages. At most five, each one
 * set, and the starting stage among them. */
static int decode_v3_tail(const uint8_t *tail, struct remappr_mouse_config *cfg)
{
	uint8_t count = tail[0];
	uint8_t stage = tail[1];

	if (count > REMAPPR_MOUSE_DPI_STAGES_MAX ||
	    (count > 0U && stage >= count)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	for (uint8_t i = 0; i < count; i++) {
		uint16_t dpi = rd_u16(&tail[2U + 2U * i]);

		if (dpi == 0U) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		cfg->dpi_stages[i] = dpi;
	}
	cfg->dpi_stage_count = count;
	cfg->dpi_stage = (count > 0U) ? stage : 0U;
	return REMAPPR_CONFIG_OK;
}

/* The tails of a version-2/3/4 table, which start at @p tail. On a refusal the
 * tail fields go back to the identity. */
static int decode_tails(const uint8_t *tail, uint16_t ver,
			struct remappr_mouse_config *cfg)
{
	int rc = decode_v2_tail(tail, cfg);

	if (rc == REMAPPR_CONFIG_OK && ver >= 3U) {
		rc = decode_v3_tail(&tail[REMAPPR_MOUSE_TBL_V2_TAIL_LEN], cfg);
	}
	if (rc == REMAPPR_CONFIG_OK && ver >= 4U) {
		cfg->report_rate_hz = rd_u16(&tail[REMAPPR_MOUSE_TBL_V2_TAIL_LEN +
						   REMAPPR_MOUSE_TBL_V3_TAIL_LEN]);
	}
	if (rc != REMAPPR_CONFIG_OK) {
		v2_identity(cfg);
		memset(cfg->dpi_stages, 0, sizeof(cfg->dpi_stages));
		cfg->dpi_stage_count = 0U;
		cfg->dpi_stage = 0U;
	}
	return rc;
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
	uint32_t tail_len = ((ver >= 2U) ? REMAPPR_MOUSE_TBL_V2_TAIL_LEN : 0U) +
			    ((ver >= 3U) ? REMAPPR_MOUSE_TBL_V3_TAIL_LEN : 0U) +
			    ((ver >= 4U) ? REMAPPR_MOUSE_TBL_V4_TAIL_LEN : 0U);

	/* Acceleration points (and the v2 tail) must fit the table frame, and the
	 * points the caller pool. */
	if (pts_len + tail_len > dlen - REMAPPR_MOUSE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > accel_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (ver >= 2U) {
		int rc = decode_tails(&data[REMAPPR_MOUSE_TBL_HDR_LEN + pts_len], ver,
				      out_cfg);

		if (rc != REMAPPR_CONFIG_OK) {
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
