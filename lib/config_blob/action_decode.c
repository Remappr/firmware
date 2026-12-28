/*
 * Remappr config blob — semantic action-binding decoder (§F, Phase F). Decodes
 * the optional, additive TBL_ACTION_BINDING table (layout documented in
 * lib/config_blob/include/remappr/config_blob.h) into a caller-owned array of
 * struct remappr_action_binding the personality output adapter consumes. Pure C,
 * fully bounds-checked — the §21 final gate, unit-tested on native_sim.
 *
 * Like the personality decoder, this validates only structural framing/bounds
 * and passes the action fields through verbatim: an unrecognized action kind is
 * left for the resolver (remappr_action_resolve) to reject, so a config built for
 * newer firmware degrades to UNSUPPORTED at emit time rather than failing to
 * decode. The table is OPTIONAL and ADDITIVE — old firmware skips table id 17.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_actions(const uint8_t *buf, size_t len,
				  struct remappr_action_binding *out,
				  uint16_t out_cap, uint16_t *out_count,
				  uint16_t *out_num_positions)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*out_count = 0;
	*out_num_positions = 0;

	/* Action bindings are optional: an absent table means "no bindings". */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_ACTION_BINDING, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_ACTION_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint16_t count         = rd_u16(&data[0]);
	uint16_t num_positions = rd_u16(&data[2]);

	/* Bindings without a position-space cannot be validated. */
	if (count > 0U && num_positions == 0U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	/* Records must fit the table frame and the caller's pool. */
	if ((uint32_t)count * REMAPPR_ACTION_TBL_REC_LEN >
	    dlen - REMAPPR_ACTION_TBL_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > out_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	const uint8_t *rec = &data[REMAPPR_ACTION_TBL_HDR_LEN];

	for (uint16_t i = 0; i < count; i++) {
		const uint8_t *r = &rec[(uint32_t)i * REMAPPR_ACTION_TBL_REC_LEN];
		uint16_t position = rd_u16(&r[0]);

		if (position >= num_positions) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (out == NULL) { /* check only */
			continue;
		}

		out[i].position       = position;
		out[i].action.kind     = r[2];
		out[i].action.reserved = r[3];
		out[i].action.code     = rd_u16(&r[4]);
		out[i].action.arg0     = rd_u16(&r[6]);
		out[i].action.arg1     = rd_u16(&r[8]);
	}

	*out_count = count;
	*out_num_positions = num_positions;
	return REMAPPR_CONFIG_OK;
}
