/*
 * Remappr config blob — MACRO table decoder + §17 private-macro redaction.
 * Decodes the optional TBL_MACRO (step lists that REMAPPR_BH_MACRO cells index,
 * §43.5; v2 adds a per-macro PRIVATE flag) and, on the control read path, zeroes
 * the step bytes of every PRIVATE macro so a write-only "secret" macro can never
 * be read back. Split out of keymap_decode.c; the cross-TU entry point is
 * kmd_decode_macros() in keymap_decode_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include "keymap_decode_internal.h"

/* TBL_MACRO versions: v1 has no per-macro flags; v2 (§17) adds a u8 flags + u8
 * reserved to each macro header, right after num_steps. This firmware reads BOTH
 * (REMAPPR_BLOB_READER_VERSION stays 1 — strictly more capable, no regression).
 * Forward-compat caveat: firmware built BEFORE v2 rejects a v2 macro table
 * (ver != 1 -> ERR_TABLE_VER) and fails the whole decode. A producer that emits
 * private macros for a fleet that may still run pre-v2 firmware must therefore
 * gate the blob with the header's min_reader_version — which in turn requires
 * bumping REMAPPR_BLOB_READER_VERSION here so this firmware advertises it can
 * honor it. (Moot until the TS compiler emits macros at all; see §44/§21.) */
#define MACRO_TBL_V1 1U
#define MACRO_TBL_V2 2U

/* Decode the optional TBL_MACRO into the macros + shared macro_steps pools. */
int kmd_decode_macros(const uint8_t *buf, size_t len,
		      const struct remappr_config_pools *pools,
		      uint16_t *out_count)
{
	const uint8_t *data;
	uint32_t dlen, off;
	uint16_t ver, count;
	uint16_t steps_used = 0U;

	*out_count = 0U;

	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_MACRO, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK; /* macros are optional */
	}
	if (ver != MACRO_TBL_V1 && ver != MACRO_TBL_V2) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < 2U) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	/* v2 prepends a u8 flags + u8 reserved to each macro header (§17). */
	const uint32_t mac_hdr = (ver >= MACRO_TBL_V2) ? 4U : 2U;

	count = rd_u16(&data[0]);
	if (count > pools->macros_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	off = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - off < mac_hdr) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint16_t ns = rd_u16(&data[off]);
		uint8_t flags = (ver >= MACRO_TBL_V2) ? data[off + 2U] : 0U;

		off += mac_hdr;
		if ((uint32_t)ns * 4U > dlen - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		if (steps_used + ns > pools->macro_steps_cap) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}

		if (pools->macros == NULL) { /* check only */
			off += (uint32_t)ns * 4U;
			steps_used = (uint16_t)(steps_used + ns);
			continue;
		}

		struct remappr_macro_step *steps =
			&pools->macro_steps[steps_used];

		for (uint16_t k = 0; k < ns; k++) {
			const uint8_t *r = &data[off + (uint32_t)k * 4U];

			steps[k].op = r[0];
			steps[k].arg = rd_u16(&r[2]);
		}
		off += (uint32_t)ns * 4U;
		steps_used = (uint16_t)(steps_used + ns);

		pools->macros[i].steps = ns > 0U ? steps : NULL;
		pools->macros[i].num_steps = ns;
		pools->macros[i].flags = flags;
	}

	*out_count = count;
	return REMAPPR_CONFIG_OK;
}

/* Scrub the private-macro step bytes of ONE TBL_MACRO v2 payload @p tbl. */
static void redact_macro_table(const uint8_t *blob, const uint8_t *tbl,
			       uint32_t dlen, uint32_t off, uint8_t *data,
			       size_t n)
{
	uint32_t p;
	uint16_t count;
	uint64_t tbl_off, win_lo, win_hi;

	if (dlen < 2U) {
		return;
	}
	tbl_off = (uint64_t)(uintptr_t)(tbl - blob); /* payload's blob-absolute offset */
	win_lo = (uint64_t)off;
	win_hi = (uint64_t)off + (uint64_t)n;

	count = rd_u16(&tbl[0]);
	p = 2U;
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - p < 4U) {
			return; /* malformed (a validated blob never reaches here) */
		}
		uint16_t ns = rd_u16(&tbl[p]);
		uint8_t flags = tbl[p + 2U];

		p += 4U;
		if ((uint32_t)ns * 4U > dlen - p) {
			return;
		}
		if (flags & REMAPPR_MACRO_FLAG_PRIVATE) {
			/* This macro's step bytes in blob-absolute coordinates, clipped
			 * to the returned window, mapped back into @p data. */
			uint64_t a = tbl_off + p;
			uint64_t b = a + (uint64_t)ns * 4U;
			uint64_t lo = a > win_lo ? a : win_lo;
			uint64_t hi = b < win_hi ? b : win_hi;

			for (uint64_t q = lo; q < hi; q++) {
				data[(size_t)(q - win_lo)] = 0U;
			}
		}
		p += (uint32_t)ns * 4U;
	}
}

/* §17 macro secrets: zero, within a chunk of the active blob, the STEP bytes of
 * every macro flagged PRIVATE in a TBL_MACRO v2 table. @p data holds blob bytes
 * [@p off, @p off + @p n); structural fields (table/macro headers, num_steps,
 * flags) are left intact so the host still sees each macro's shape — only the
 * op/arg secret payload is hidden, so a private macro "can never be read back"
 * over the control protocol. A no-op when the blob has no macro table or carries
 * only the legacy v1 (flag-less) table. The blob must already be validated (the
 * store only hands out validated active bytes); bounds are re-checked defensively.
 *
 * EVERY TBL_MACRO table is scrubbed, not just the first: the validator admits
 * duplicate table ids and the decoder reads only the first, so a second (shadow)
 * copy is never executed — but it is still part of the blob a host can read. */
void remappr_config_redact_private_macros(const uint8_t *blob, size_t blob_len,
					  uint32_t off, uint8_t *data, size_t n)
{
	struct remappr_blob_iter it;
	const uint8_t *tbl;
	uint32_t dlen;
	uint16_t id, ver;

	if (blob == NULL || data == NULL || n == 0U) {
		return;
	}
	remappr_blob_iter_init(&it, blob, blob_len);
	while (remappr_blob_iter_next(&it, &id, &ver, &tbl, &dlen)) {
		/* v1 has no private flag. */
		if (id == REMAPPR_TBL_MACRO && ver >= MACRO_TBL_V2) {
			redact_macro_table(blob, tbl, dlen, off, data, n);
		}
	}
}
