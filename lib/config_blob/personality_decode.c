/*
 * Remappr config blob — declared-personality decoder (§29, Phase D). Decodes the
 * optional TBL_PERSONALITY table (layout documented in
 * lib/config_blob/include/remappr/config_blob.h) into an enum remappr_personality. Pure C, fully
 * bounds-checked — the §21 final gate, unit-tested on native_sim.
 *
 * The codec deliberately does NOT reject an unrecognized personality value: it
 * passes the raw byte through and lets the role manager decide whether the board
 * can honor it, so a config built for a newer firmware degrades to the safe
 * default on older firmware instead of failing to decode.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/cluster_id.h>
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

/* One append-only byte of TBL_PERSONALITY at @p off into @p out, which the
 * caller presets to the default an absent table or a shorter (older) producer
 * means. */
static int decode_byte(const uint8_t *buf, size_t len, uint32_t off, uint8_t *out)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen > off) {
		*out = data[off];
	}
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_role(const uint8_t *buf, size_t len,
			       uint8_t *role_flags_out)
{
	/* Absent, or a producer that predates the role_flags byte: unset (VALID
	 * clear), so the Kconfig default stands. */
	*role_flags_out = 0U;
	return decode_byte(buf, len, REMAPPR_PERSONALITY_ROLE_OFF, role_flags_out);
}

int remappr_config_decode_fwd_mode(const uint8_t *buf, size_t len,
				   uint8_t *fwd_mode_out)
{
	/* Absent, or a producer that predates the fwd_mode byte: mode B (RESOLVED),
	 * so every pre-§N4c blob keeps resolved-HID forwarding. */
	*fwd_mode_out = REMAPPR_FWD_MODE_RESOLVED;
	return decode_byte(buf, len, REMAPPR_PERSONALITY_FWD_OFF, fwd_mode_out);
}

int remappr_config_decode_cluster_mode(const uint8_t *buf, size_t len,
				       uint8_t *cluster_mode_out)
{
	/* Absent, or every pre-D3 blob (the byte was reserved 0): AUTO. */
	*cluster_mode_out = REMAPPR_CLUSTER_MODE_AUTO;
	return decode_byte(buf, len, REMAPPR_PERSONALITY_CLUSTER_MODE_OFF, cluster_mode_out);
}

int remappr_config_decode_cluster_power(const uint8_t *buf, size_t len,
					uint8_t *cluster_power_out)
{
	*cluster_power_out = 0U; /* absent or pre-part-7 blob: AUTO */
	return decode_byte(buf, len, REMAPPR_PERSONALITY_CLUSTER_POWER_OFF, cluster_power_out);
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
