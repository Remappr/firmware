/*
 * TBL_AUTOCORRECT decode (§5.2-E) — the on-device autocorrect dictionary.
 *
 * The payload is the serialized trie described in lib/autocorrect/include/remappr/autocorrect.h,
 * carried verbatim. This decoder hands back a POINTER INTO the caller's blob
 * rather than a copy: the matcher walks the dictionary in place, so on a device
 * whose active config lives in flash the dictionary costs no RAM at all.
 *
 * It deliberately does NOT validate the trie's structure — that would make the
 * blob codec depend on lib/autocorrect, and the two are otherwise independent.
 * The engine validates at bind time (remappr_engine_set_autocorrect_dict) and
 * refuses a dictionary that fails, which is also the only place that knows
 * whether autocorrect is compiled in at all.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U

int remappr_config_decode_autocorrect(const uint8_t *buf, size_t len,
				      const uint8_t **dict, uint32_t *dict_len)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (dict == NULL || dict_len == NULL) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	*dict = NULL;
	*dict_len = 0U;

	/* Optional: an absent table means this board simply does not correct. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_AUTOCORRECT, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	/* An empty table is not an error — it is how an app clears the dictionary
	 * without having to drop the table from the blob. */
	if (dlen == 0U) {
		return REMAPPR_CONFIG_OK;
	}

	*dict = data;
	*dict_len = dlen;
	return REMAPPR_CONFIG_OK;
}
