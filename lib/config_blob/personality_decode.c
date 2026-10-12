/*
 * Remappr config blob — declared-personality decoder (§29, Phase D). Decodes the
 * optional TBL_PERSONALITY table (layout documented in
 * include/remappr/config_blob.h) into an enum remappr_personality. Pure C, fully
 * bounds-checked — the §21 final gate, unit-tested on native_sim.
 *
 * The codec deliberately does NOT reject an unrecognized personality value: it
 * passes the raw byte through and lets the role manager decide whether the board
 * can honor it, so a config built for a newer firmware degrades to the safe
 * default on older firmware instead of failing to decode.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_personality(const uint8_t *buf, size_t len,
				      enum remappr_personality *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*out = REMAPPR_PERSONALITY_UNKNOWN;

	/* Personality is optional: an absent table means "unknown / use default". */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_PERSONALITY_TBL_MIN_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	/* Pass the value through verbatim; trailing reserved bytes are skipped. */
	*out = (enum remappr_personality)data[0];
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_role(const uint8_t *buf, size_t len,
			       uint8_t *role_flags_out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	/* Absent table, or a producer that predates the role_flags byte, leaves
	 * the role unset (VALID clear) so the Kconfig default stands. */
	*role_flags_out = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	/* role_flags is the append-only byte at REMAPPR_PERSONALITY_ROLE_OFF; a
	 * shorter (personality-only) table simply carries no role. */
	if (dlen > REMAPPR_PERSONALITY_ROLE_OFF) {
		*role_flags_out = data[REMAPPR_PERSONALITY_ROLE_OFF];
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_fwd_mode(const uint8_t *buf, size_t len,
				   uint8_t *fwd_mode_out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	/* Absent table, or a producer that predates the fwd_mode byte, selects
	 * mode B (RESOLVED) so every pre-§N4c blob keeps resolved-HID forwarding. */
	*fwd_mode_out = REMAPPR_FWD_MODE_RESOLVED;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	/* fwd_mode is the append-only byte at REMAPPR_PERSONALITY_FWD_OFF; a shorter
	 * (personality-only or role-only) table carries no mode -> mode B. */
	if (dlen > REMAPPR_PERSONALITY_FWD_OFF) {
		*fwd_mode_out = data[REMAPPR_PERSONALITY_FWD_OFF];
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_check_personality(const uint8_t *buf, size_t len,
				     enum remappr_personality want)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_PERSONALITY_TBL_MIN_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	return (data[0] == (uint8_t)want) ? REMAPPR_CONFIG_OK
					  : REMAPPR_CONFIG_ERR_DEVICE;
}
