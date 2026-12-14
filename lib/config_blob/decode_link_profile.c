/*
 * Remappr config blob — LINK_PROFILE table decoder (§8, N6). Decodes the
 * optional TBL_LINK_PROFILE (base profile byte + per-knob override records) and
 * resolves it against the firmware constraint table into the effective link
 * knobs. Mirrors decode_cluster.c: a standalone table consumed outside the
 * behavior engine. Pure C, fully bounds-checked — the §21 final gate.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/link_profile.h>
#include <remappr/byte_order.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_link_profile(const uint8_t *buf, size_t len,
				       struct remappr_link_profile *out,
				       bool *present)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	/* Absent table = the balanced default (default-equivalence invariant). */
	remappr_link_profile_default(out);
	*present = false;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LINK_PROFILE, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_LINK_PROFILE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint8_t profile_id = data[0];
	uint8_t ovr_count  = data[1];

	/* Overrides must fit both the table frame and the fixed decode pool. */
	if ((uint32_t)ovr_count * REMAPPR_LINK_PROFILE_OVR_WIRE >
	    dlen - REMAPPR_LINK_PROFILE_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (ovr_count > REMAPPR_LINK_PROFILE_OVR_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	struct remappr_link_profile_override ovr[REMAPPR_LINK_PROFILE_OVR_MAX];
	const uint8_t *base = &data[REMAPPR_LINK_PROFILE_TBL_HDR_LEN];

	for (uint8_t i = 0; i < ovr_count; i++) {
		const uint8_t *p =
			&base[(uint32_t)i * REMAPPR_LINK_PROFILE_OVR_WIRE];

		ovr[i].knob  = p[0];
		ovr[i].value = rd_u32(&p[1]);
	}

	uint8_t bad_knob = 0;
	enum remappr_link_profile_status s = remappr_link_profile_resolve(
		profile_id, ovr, ovr_count, out, &bad_knob);

	if (s != REMAPPR_LINK_PROFILE_OK) {
		/* Unknown profile/knob or an out-of-range / dependency-violating
		 * value — an invalid combo the constraint table rejects (the app
		 * should never submit one). Reset to the safe default so a caller
		 * that ignores the error still gets valid knobs. */
		remappr_link_profile_default(out);
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	*present = true;
	return REMAPPR_CONFIG_OK;
}
