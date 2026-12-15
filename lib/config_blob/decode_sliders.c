/*
 * Remappr config blob — SLIDER table decoder (slider part design §4b): what
 * each slider does, per layer. LEVEL entries set one of the device's own
 * values; STEPS entries fire BEHAVIOR-table outputs, resolved like the encoder
 * table's. Wire layout in lib/config_blob/include/remappr/config_blob.h. The entry point for
 * the keymap is kmd_decode_sliders() in keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — per-kind entry checks keyed by the kind byte; an unknown kind is refused.

#include <stdbool.h>

#include <remappr/byte_order.h>
#include <remappr/config_blob.h>

#include "keymap_decode_internal.h"

#define ENTRY_LEN REMAPPR_SLIDER_TBL_ENTRY_LEN

/* The table in place: OK with *count 0 when absent. */
static int find_sliders(const uint8_t *buf, size_t len, const uint8_t **entries,
			uint16_t *count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*entries = NULL;
	*count = 0U;
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_SLIDER, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK; /* sliders are optional */
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	const uint16_t n = rd_u16(&data[0]);

	if ((uint32_t)n * ENTRY_LEN > dlen - 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	*entries = &data[2];
	*count = n;
	return REMAPPR_CONFIG_OK;
}

/* ---- per-kind checks of one wire entry -------------------------------------- */

static bool level_ok(const uint8_t *p)
{
	return p[3] >= REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS && p[3] < REMAPPR_SLIDER_TARGET_COUNT &&
	       rd_u16(&p[6]) == REMAPPR_SLIDER_BH_NONE && rd_u16(&p[8]) == REMAPPR_SLIDER_BH_NONE;
}

static bool steps_ok(const uint8_t *p)
{
	return p[3] >= 1U && p[3] <= REMAPPR_SLIDER_STEPS_MAX && p[4] == 0U && p[5] == 0U;
}

/* Kind -> its check (Dispatch Map); a kind not listed is refused. */
static bool (*const kind_ok[])(const uint8_t *p) = {
	[REMAPPR_SLIDER_KIND_LEVEL] = level_ok,
	[REMAPPR_SLIDER_KIND_STEPS] = steps_ok,
};

static bool entry_ok(const uint8_t *p)
{
	const uint8_t kind = p[2];

	return kind < sizeof(kind_ok) / sizeof(kind_ok[0]) && kind_ok[kind] != NULL &&
	       kind_ok[kind](p);
}

static int decode_entry(const uint8_t *p, const struct remappr_config_pools *pools,
			uint16_t num_behaviors, struct remappr_slider_binding *out)
{
	if (!entry_ok(p)) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	*out = (struct remappr_slider_binding){
		.slider = p[0], .layer = p[1], .kind = p[2], .arg = p[3], .min = p[4], .max = p[5],
	};
	const int rc = kmd_resolve_output(pools, num_behaviors, rd_u16(&p[6]), &out->up);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	return kmd_resolve_output(pools, num_behaviors, rd_u16(&p[8]), &out->down);
}

int kmd_decode_sliders(const uint8_t *buf, size_t len, const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint8_t *out_count)
{
	const uint8_t *entries;
	uint16_t count;

	*out_count = 0U;
	int rc = find_sliders(buf, len, &entries, &count);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	if (count > pools->sliders_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	for (uint16_t i = 0; i < count; i++) {
		struct remappr_slider_binding tmp; /* check only: no pool */

		rc = decode_entry(&entries[(size_t)i * ENTRY_LEN], pools, num_behaviors,
				  pools->sliders != NULL ? &pools->sliders[i] : &tmp);
		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
	}
	*out_count = (uint8_t)count;
	return REMAPPR_CONFIG_OK;
}

int remappr_config_sliders_check(const uint8_t *buf, size_t len, uint8_t slider_count)
{
	const uint8_t *entries;
	uint16_t count;
	const int rc = find_sliders(buf, len, &entries, &count);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	for (uint16_t i = 0; i < count; i++) {
		if (entries[(size_t)i * ENTRY_LEN] >= slider_count) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
	}
	return REMAPPR_CONFIG_OK;
}
