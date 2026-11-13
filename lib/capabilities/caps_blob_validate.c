/*
 * Caps-aware config blob validation (§4 + §21). Layers a capability check on
 * top of the unchanged structural validator: a blob may only enable hardware
 * the board physically has. Pure C over the config_blob iterator, so it is
 * unit-tested and fuzzable on native_sim alongside the codec.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/capabilities.h>
#include <remappr/config_blob.h>

/*
 * Map a present table to the capability it demands. Most tables are pure logic
 * (LAYER/BINDING/BEHAVIOR/COMBO/MACRO/…) and demand nothing. Only tables that
 * drive physical hardware are gated here; extend this as new hardware tables
 * land. RGB is special-cased: a TBL_RGB whose mode is DISABLED carries no
 * per-key map and needs no RGB hardware, so it is not gated.
 */
static uint32_t table_required_caps(uint16_t table_id, const uint8_t *data, uint32_t data_len)
{
	switch (table_id) {
	case REMAPPR_TBL_RGB:
		if (data_len >= 1U && data[0] != REMAPPR_RGB_MODE_DISABLED) {
			return REMAPPR_CAP_RGB;
		}
		return 0U;
	case REMAPPR_TBL_PERSONALITY:
		/* The personality table itself demands no hardware: it only names
		 * the desired identity. Whether the board can honor that identity
		 * is decided by the role manager (remappr_role_resolve), not here. */
		return 0U;
	case REMAPPR_TBL_ENCODER:
		/* A non-empty encoder table binds physical rotary encoders (§4a),
		 * so a board without one cannot honor it. An empty table (count 0)
		 * demands nothing. Record count is at data[0..1]. */
		if (data_len >= 2U && (data[0] != 0U || data[1] != 0U)) {
			return REMAPPR_CAP_ENCODERS;
		}
		return 0U;
	case REMAPPR_TBL_SLIDER:
		/* A non-empty slider table binds physical sliders (slider part
		 * design §4b). Record count is at data[0..1]. */
		if (data_len >= 2U && (data[0] != 0U || data[1] != 0U)) {
			return REMAPPR_CAP_SLIDERS;
		}
		return 0U;
	case REMAPPR_TBL_MOUSE:
		/* A mouse table that sets a sensor resolution or an accel curve
		 * binds a physical pointing device (§15, §4b), so a board without
		 * one cannot honor it. A header-only table with no cpi and no accel
		 * points (auto-layer timeout alone) demands no pointer. cpi is at
		 * data[0..1], accel_point_count at data[4]. */
		if (data_len >= REMAPPR_MOUSE_TBL_HDR_LEN &&
		    (data[0] != 0U || data[1] != 0U || data[4] != 0U)) {
			return REMAPPR_CAP_POINTER;
		}
		return 0U;
	default:
		return 0U;
	}
}

int remappr_caps_validate_blob(const uint8_t *buf, size_t len,
			       const struct remappr_capabilities *board,
			       struct remappr_blob_header *out_header)
{
	struct remappr_blob_header hdr;
	int rc = remappr_blob_validate(buf, len, &hdr);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	uint32_t needed = 0U;
	struct remappr_blob_iter it;
	uint16_t id;
	uint16_t version;
	const uint8_t *data;
	uint32_t data_len;

	remappr_blob_iter_init(&it, buf, len);
	while (remappr_blob_iter_next(&it, &id, &version, &data, &data_len)) {
		needed |= table_required_caps(id, data, data_len);
	}

	if (!remappr_caps_has(board, needed)) {
		return REMAPPR_CONFIG_ERR_CAPABILITY;
	}

	if (out_header != NULL) {
		*out_header = hdr;
	}
	return REMAPPR_CONFIG_OK;
}
