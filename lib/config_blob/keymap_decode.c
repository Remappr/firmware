/*
 * Remappr config blob — keymap decoder (see include/remappr/config_blob.h).
 *
 * Expands the BEHAVIOR / LAYER / BINDING / COMBO tables of a validated blob
 * into the engine's read-only structs (lib/behavior), re-checking every bound
 * and cross-table reference. This is the firmware "final gate" (§21): even a
 * blob the compiler swears is good is re-validated before it can drive keys.
 *
 * Table payload layouts (little-endian, table_version 1):
 *
 *   LAYER    : u16 num_layers, u16 num_positions,
 *              u16 default_tapping_term_ms, u16 release_debounce_ms
 *   BEHAVIOR : u16 count, then count × 16-byte record:
 *                u8 type, u8 flavor, u8 flags, u8 _pad,
 *                u16 tap, u16 hold, u16 tapping_term_ms,
 *                u16 quick_tap_ms, u16 require_prior_idle_ms, u16 _reserved
 *   BINDING  : (num_layers*num_positions) × u16 behavior_index   (layer-major)
 *   COMBO    : u16 count, then per combo:
 *                u16 num_positions, u16 timeout_ms, u8 layer, u8 _pad,
 *                u16 output_behavior_index, num_positions × u16 position
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U
#define BEHAVIOR_RECORD_LEN   16U

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int decode_behaviors(const uint8_t *buf, size_t len,
			    const struct remappr_config_pools *pools,
			    uint16_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_BEHAVIOR, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint16_t count = rd_u16(&data[0]);

	if ((uint32_t)count * BEHAVIOR_RECORD_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > pools->behaviors_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	for (uint16_t i = 0; i < count; i++) {
		const uint8_t *r = &data[2U + (uint32_t)i * BEHAVIOR_RECORD_LEN];
		struct remappr_behavior *b = &pools->behaviors[i];

		memset(b, 0, sizeof(*b));
		b->type   = r[0];
		b->flavor = r[1];
		b->flags  = r[2];
		/* r[3] reserved padding */
		b->tap                   = rd_u16(&r[4]);
		b->hold                  = rd_u16(&r[6]);
		b->tapping_term_ms       = rd_u16(&r[8]);
		b->quick_tap_ms          = rd_u16(&r[10]);
		b->require_prior_idle_ms = rd_u16(&r[12]);
		/* r[14..15] reserved (positional trigger handling lands later) */
		b->trigger_positions = NULL;
		b->num_trigger_positions = 0U;
	}

	*out_count = count;
	return REMAPPR_CONFIG_OK;
}

static int decode_combos(const uint8_t *buf, size_t len,
			 const struct remappr_config_pools *pools,
			 uint16_t num_behaviors, uint16_t num_positions,
			 uint8_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t pos_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_COMBO, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* combos are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	count = rd_u16(&data[0]);
	if (count > pools->combos_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < 8U) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t np      = rd_u16(&data[off]);
		uint16_t timeout = rd_u16(&data[off + 2]);
		uint8_t  layer   = data[off + 4];
		uint16_t out_idx = rd_u16(&data[off + 6]);

		off += 8U;
		if ((uint32_t)np * 2U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (out_idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		if (pos_used + np > pools->combo_positions_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		uint16_t *plist = &pools->combo_positions[pos_used];

		for (uint16_t k = 0; k < np; k++) {
			uint16_t p = rd_u16(&data[off + (uint32_t)k * 2U]);

			if (p >= num_positions) {
				return REMAPPR_CONFIG_ERR_REFERENCE;
			}
			plist[k] = p;
		}
		off += (uint32_t)np * 2U;
		pos_used = (uint16_t)(pos_used + np);

		struct remappr_combo *c = &pools->combos[i];

		memset(c, 0, sizeof(*c));
		c->positions     = plist;
		c->num_positions = (uint8_t)np;
		c->timeout_ms    = timeout;
		c->layer         = layer;
		c->output        = pools->behaviors[out_idx];
	}

	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_keymap(const uint8_t *buf, size_t len,
				 const struct remappr_config_pools *pools,
				 struct remappr_keymap *out_km)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;
	int rc;

	rc = remappr_blob_validate(buf, len, NULL);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* LAYER: dimensions. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_LAYER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 8U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	uint16_t num_layers = rd_u16(&data[0]);
	uint16_t num_positions = rd_u16(&data[2]);
	uint16_t default_term_ms = rd_u16(&data[4]);
	uint16_t release_debounce_ms = rd_u16(&data[6]);

	if (num_layers == 0U || num_positions == 0U) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	uint32_t num_cells = (uint32_t)num_layers * num_positions;

	if (num_cells > pools->cells_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	/* BEHAVIOR: the record pool the bindings index into. */
	uint16_t num_behaviors;

	rc = decode_behaviors(buf, len, pools, &num_behaviors);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	/* BINDING: one behavior index per cell (layer-major), expanded inline. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_BINDING, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_ERR_MISSING;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen != num_cells * 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	for (uint32_t i = 0; i < num_cells; i++) {
		uint16_t idx = rd_u16(&data[i * 2U]);

		if (idx >= num_behaviors) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		pools->cells[i] = pools->behaviors[idx];
	}

	/* COMBO: optional. */
	uint8_t num_combos;

	rc = decode_combos(buf, len, pools, num_behaviors, num_positions,
			   &num_combos);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}

	memset(out_km, 0, sizeof(*out_km));
	out_km->cells = pools->cells;
	out_km->num_layers = (uint8_t)num_layers;
	out_km->num_positions = num_positions;
	out_km->combos = num_combos > 0U ? pools->combos : NULL;
	out_km->num_combos = num_combos;
	out_km->default_tapping_term_ms = default_term_ms;
	out_km->release_debounce_ms = release_debounce_ms;

	return REMAPPR_CONFIG_OK;
}
