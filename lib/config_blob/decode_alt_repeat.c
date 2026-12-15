/*
 * Alternate-repeat pairs. A NULL output validates a push without touching live state.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>
#include <remappr/byte_order.h>
#include "keymap_decode_internal.h"

#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
int kmd_decode_alt_repeat(const uint8_t *buf, size_t len, struct remappr_keymap *km)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_ALT_REPEAT, &ver, &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U || dlen != 2U + 2U * rd_u16(data)) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	uint16_t count = rd_u16(data);

	if (count > CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	/* Every usage has a unique inverse. Reserve zero for no match. */
	uint8_t seen[32] = {1U};

	for (size_t i = 2U; i < dlen; i++) {
		uint8_t usage = data[i];
		uint8_t mask = (uint8_t)(1U << (usage % 8U));

		if ((seen[usage / 8U] & mask) != 0U) {
			return REMAPPR_CONFIG_ERR_REFERENCE;
		}
		seen[usage / 8U] |= mask;
	}
	if (km == NULL) {
		return REMAPPR_CONFIG_OK;
	}
	km->custom_alt_repeat = true;
	km->num_alt_pairs = (uint8_t)count;
	memcpy(km->alt_pairs, data + 2U, dlen - 2U);
	return REMAPPR_CONFIG_OK;
}
#endif
