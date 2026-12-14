/*
 * Remappr config blob — JOYSTICK table decoder (input-layout plan §4): the
 * hat ways and, per analog input, its report axis, invert, response curve and
 * deadzones. Decodes the optional TBL_JOYSTICK (layout documented in
 * lib/config_blob/include/remappr/config_blob.h) into a remappr_joystick_config the joystick
 * app applies. Pure C, bounds-checked, unit-tested on native_sim. Calibration
 * is the unit's, never the config's.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — table decoder mirroring decode_mouse.c; guard clauses per field, one caller per image

#include <string.h>

#include <remappr/config_blob.h>

#define TBL_VERSION_MAX 2U

static void defaults(struct remappr_joystick_config *out)
{
	memset(out, 0, sizeof(*out));
	out->hat_ways = REMAPPR_JOY_HAT_8WAY;
	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		remappr_joy_axis_defaults(&out->axis[i], i);
	}
}

/* One entry's config: v1 the whole shaping, v2 the report axis only. */
static void entry_cfg(const uint8_t *e, uint16_t ver, struct remappr_joy_axis_cfg *cfg)
{
	remappr_joy_axis_defaults(cfg, e[0]);
	cfg->out_axis = e[1];
	if (ver == 1U) {
		cfg->flags = (uint8_t)(e[2] & REMAPPR_JOY_AXIS_FLAGS_KNOWN);
		cfg->curve = e[3];
		cfg->inner_pct = e[4];
		cfg->outer_pct = e[5];
	}
}

/* One entry into @p out; each input at most once and in range. */
static int decode_entry(const uint8_t *e, uint16_t ver, struct remappr_joystick_config *out)
{
	uint8_t input = e[0];
	struct remappr_joy_axis_cfg cfg;

	entry_cfg(e, ver, &cfg);
	if (input >= REMAPPR_JOY_INPUTS_MAX || (out->axis_set & (1U << input)) ||
	    !remappr_joy_axis_cfg_ok(&cfg)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	out->axis[input] = cfg;
	out->axis_set |= (uint8_t)(1U << input);
	return REMAPPR_CONFIG_OK;
}

static int decode_body(const uint8_t *data, uint32_t dlen, uint16_t ver,
		       struct remappr_joystick_config *out)
{
	uint8_t hat_ways = data[0];
	uint8_t count = data[1];
	const uint32_t entry_len = (ver == 1U) ? REMAPPR_JOYSTICK_TBL_AXIS_LEN
					       : REMAPPR_JOYSTICK_TBL_AXIS_LEN_V2;

	if (hat_ways != 0U && hat_ways != REMAPPR_JOY_HAT_4WAY &&
	    hat_ways != REMAPPR_JOY_HAT_8WAY) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (count > REMAPPR_JOY_INPUTS_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if ((uint32_t)count * entry_len > dlen - REMAPPR_JOYSTICK_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	out->hat_ways = (hat_ways == 0U) ? REMAPPR_JOY_HAT_8WAY : hat_ways;
	for (uint8_t i = 0; i < count; i++) {
		int rc = decode_entry(&data[REMAPPR_JOYSTICK_TBL_HDR_LEN + i * entry_len], ver,
				      out);

		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_joystick(const uint8_t *buf, size_t len,
				   struct remappr_joystick_config *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	defaults(out);
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_JOYSTICK, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* optional: absent keeps the defaults */
	}
	if (ver == 0U || ver > TBL_VERSION_MAX) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_JOYSTICK_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	int rc = decode_body(data, dlen, ver, out);

	if (rc != REMAPPR_CONFIG_OK) {
		defaults(out);
		return rc;
	}
	out->version = (uint8_t)ver;
	return rc;
}
