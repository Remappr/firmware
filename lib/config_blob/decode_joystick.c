/*
 * Remappr config blob — JOYSTICK table decoder (input-layout plan §4): the
 * hat ways and, per analog input, its report axis, invert, response curve and
 * deadzones. Decodes the optional TBL_JOYSTICK (layout documented in
 * include/remappr/config_blob.h) into a remappr_joystick_config the joystick
 * app applies. Pure C, bounds-checked, unit-tested on native_sim. Calibration
 * is the unit's, never the config's.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — table decoder mirroring decode_mouse.c; guard clauses per field, one caller per image

#include <string.h>

#include <remappr/config_blob.h>

#define TBL_VERSION_SUPPORTED 1U

static void defaults(struct remappr_joystick_config *out)
{
	memset(out, 0, sizeof(*out));
	out->hat_ways = REMAPPR_JOY_HAT_8WAY;
	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		remappr_joy_axis_defaults(&out->axis[i], i);
	}
}

/* One 8-byte entry into @p out; each input at most once and in range. */
static int decode_entry(const uint8_t *e, struct remappr_joystick_config *out)
{
	uint8_t input = e[0];
	struct remappr_joy_axis_cfg cfg = {
		.out_axis = e[1],
		.flags = (uint8_t)(e[2] & REMAPPR_JOY_AXIS_FLAGS_KNOWN),
		.curve = e[3],
		.inner_pct = e[4],
		.outer_pct = e[5],
	};

	if (input >= REMAPPR_JOY_INPUTS_MAX || (out->axis_set & (1U << input)) ||
	    !remappr_joy_axis_cfg_ok(&cfg)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	out->axis[input] = cfg;
	out->axis_set |= (uint8_t)(1U << input);
	return REMAPPR_CONFIG_OK;
}

static int decode_body(const uint8_t *data, uint32_t dlen,
		       struct remappr_joystick_config *out)
{
	uint8_t hat_ways = data[0];
	uint8_t count = data[1];

	if (hat_ways != 0U && hat_ways != REMAPPR_JOY_HAT_4WAY &&
	    hat_ways != REMAPPR_JOY_HAT_8WAY) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if (count > REMAPPR_JOY_INPUTS_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	if ((uint32_t)count * REMAPPR_JOYSTICK_TBL_AXIS_LEN >
	    dlen - REMAPPR_JOYSTICK_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	out->hat_ways = (hat_ways == 0U) ? REMAPPR_JOY_HAT_8WAY : hat_ways;
	for (uint8_t i = 0; i < count; i++) {
		int rc = decode_entry(&data[REMAPPR_JOYSTICK_TBL_HDR_LEN +
					    i * REMAPPR_JOYSTICK_TBL_AXIS_LEN],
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
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_JOYSTICK_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	int rc = decode_body(data, dlen, out);

	if (rc != REMAPPR_CONFIG_OK) {
		defaults(out);
	}
	return rc;
}
