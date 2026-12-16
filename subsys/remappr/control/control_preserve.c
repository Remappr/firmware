/*
 * Guarded config writes and protected-data preservation (behavior-editing plan
 * v3 §5 "Private data and whole-config writes").
 *
 * A host never reads a private macro's steps or the cluster key, so a whole
 * config it writes back cannot carry them. A guarded write names, by typed
 * reference, which secret of the ACTIVE config goes where in the new blob; the
 * host sends zeros there. While the chunks stream into the inactive slot, the
 * device copies each secret from the active blob (held in the store's scratch)
 * into place, renumbering CALL steps through the host's old -> new macro map,
 * and fixes the header CRC before the header is written, using the CRC's
 * linearity (config_preserve.h), so flash is written once, in order, with no
 * second blob buffer. COMMIT then checks the base revision is still active,
 * that every carried secret landed on a region the read path hides, and that
 * no secret is left blank. Every write, guarded or not, is refused when it
 * would store a blanked secret: that is a redacted read-back replayed by a
 * writer that cannot preserve it.
 *
 * One session per image (the control core serializes its writers).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "control_preserve.h"

#include <remappr/config_blob.h>
#include <remappr/config_preserve.h>
#include <remappr/control.h>
#include <remappr/byte_order.h>

#include <string.h>

#define ENTRIES_MAX CONFIG_REMAPPR_CONTROL_PRESERVE_ENTRIES
#define MAP_MAX     CONFIG_REMAPPR_CONTROL_PRESERVE_MAP
#define ADD_ARG_LEN 10U
#define HDR_CRC_OFF 16U

struct entry {
	uint8_t  kind;
	uint32_t src; /* offset in the active blob */
	uint32_t dst; /* offset in the new blob */
	uint32_t len;
};

static struct {
	bool     open;      /* a guarded session is staging */
	bool     crc_fixed; /* the header chunk has been written */
	int8_t   base_slot;
	uint32_t base_version;
	uint8_t  reason;    /* status the stage check refused with, or 0 */
	uint8_t  n;
	struct entry e[ENTRIES_MAX];
	uint16_t map_len;
	uint16_t map[MAP_MAX];
	uint16_t hold;      /* bytes held in buf until the header is whole */
	/* The chunk being merged; until the header is whole, the chunks so far
	 * (each is write-block sized, so their sum is too). */
	uint8_t  buf[REMAPPR_BLOB_HEADER_LEN + REMAPPR_CONTROL_FRAME_CAP];
} ps;

static void wipe(void *p, size_t n)
{
	volatile uint8_t *v = p;

	while (n-- > 0U) {
		*v++ = 0U;
	}
}

static bool base_current(const struct remappr_config_store *store)
{
	return remappr_config_store_active_index(store) == ps.base_slot &&
	       remappr_config_store_active_version(store) == ps.base_version;
}

static int stage_check(void *user, const uint8_t *blob, size_t len)
{
	const struct remappr_config_store *store = user;

	ps.reason = 0U;
	if (ps.open) {
		if (!base_current(store)) {
			ps.reason = REMAPPR_CTRL_ERR_CONFLICT;
			return -1;
		}
		for (uint8_t i = 0; i < ps.n; i++) {
			if (!remappr_config_is_secret_region(blob, len, ps.e[i].kind,
							     ps.e[i].dst, ps.e[i].len)) {
				ps.reason = REMAPPR_CTRL_ERR_INVALID;
				return -1;
			}
		}
	}
	if (remappr_config_has_blanked_secret(blob, len)) {
		ps.reason = REMAPPR_CTRL_ERR_PROTECTED;
		return -1;
	}
	return 0;
}

void ctrl_preserve_attach(struct remappr_config_store *store)
{
	remappr_config_store_set_stage_check(store, stage_check, store);
}

uint8_t ctrl_preserve_status(uint8_t status)
{
	uint8_t reason = ps.reason;

	ps.reason = 0U;
	return (status == REMAPPR_CTRL_ERR_INVALID && reason != 0U) ? reason : status;
}

void ctrl_preserve_end(void)
{
	ps.open = false;
	ps.hold = 0U;
	ps.n = 0U;
	ps.map_len = 0U;
}

void ctrl_preserve_commit_failed(struct remappr_config_store *store)
{
	if (ps.open) {
		/* A refused guarded blob may hold secrets at a place the host
		 * chose; never leave it behind in flash. */
		(void)remappr_config_store_rollback(store);
	}
	ctrl_preserve_end();
}

uint8_t ctrl_preserve_revision(struct remappr_config_store *store, uint8_t *data,
			       size_t dcap, uint16_t *dlen)
{
	const uint8_t *blob = NULL;
	size_t len = 0;
	bool active = remappr_config_store_active(store, &blob, &len) == REMAPPR_STORE_OK;

	if (dcap < REMAPPR_CONTROL_CONFIG_REVISION_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	data[0] = 1U;
	data[1] = REMAPPR_CONFIG_REV_GUARDED |
		  (active ? REMAPPR_CONFIG_REV_ACTIVE : 0U) |
		  (active && remappr_config_has_secret(blob, len) ? REMAPPR_CONFIG_REV_PROTECTED
								  : 0U);
	wr_u32(&data[2], active ? remappr_config_store_active_version(store) : 0U);
	wr_u32(&data[6], active ? remappr_config_view_crc(blob, len) : 0U);
	wr_u32(&data[10], active ? (uint32_t)len : 0U);
	*dlen = REMAPPR_CONTROL_CONFIG_REVISION_LEN;
	return REMAPPR_CTRL_OK;
}

uint8_t ctrl_preserve_begin(struct remappr_config_store *store, const uint8_t *arg,
			    uint16_t arg_len)
{
	const uint8_t *blob;
	size_t len;
	uint32_t ver = 0U, crc = 0U;

	if (arg_len < 8U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (remappr_config_store_active(store, &blob, &len) == REMAPPR_STORE_OK) {
		ver = remappr_config_store_active_version(store);
		crc = remappr_config_view_crc(blob, len);
	}
	ctrl_preserve_end();
	if (rd_u32(&arg[0]) != ver || rd_u32(&arg[4]) != crc) {
		return REMAPPR_CTRL_ERR_CONFLICT;
	}

	int rc = remappr_config_store_stage_begin(store);

	if (rc != REMAPPR_STORE_OK) {
		return rc == REMAPPR_STORE_ERR_IO ? REMAPPR_CTRL_ERR_STORAGE
						  : REMAPPR_CTRL_ERR_STATE;
	}
	ps.open = true;
	ps.crc_fixed = false;
	ps.hold = 0U;
	ps.base_slot = (int8_t)remappr_config_store_active_index(store);
	ps.base_version = ver;
	return REMAPPR_CTRL_OK;
}

/* Entries and the map may be set only before the first chunk. */
static bool before_chunks(const struct remappr_config_store *store)
{
	return ps.open && ps.hold == 0U && remappr_config_store_staging(store) &&
	       remappr_config_store_stage_offset(store) == 0U;
}

uint8_t ctrl_preserve_add(struct remappr_config_store *store, const uint8_t *arg,
			  uint16_t arg_len)
{
	const uint8_t *blob;
	size_t len;
	uint32_t src = 0U, nbytes = 0U;

	if (!before_chunks(store)) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	if (arg_len < ADD_ARG_LEN || arg[1] != 0U || ps.n >= ENTRIES_MAX) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (remappr_config_store_active(store, &blob, &len) != REMAPPR_STORE_OK) {
		return REMAPPR_CTRL_ERR_INVALID; /* nothing to carry */
	}

	uint8_t kind = arg[0];
	uint16_t source = rd_u16(&arg[2]);
	uint32_t dst = rd_u32(&arg[4]);
	uint32_t want = rd_u16(&arg[8]);
	int found = kind == REMAPPR_SECRET_MACRO ? remappr_config_private_macro(blob, len, source,
										&src, &nbytes)
		    : kind == REMAPPR_SECRET_KEY && source == 0U
			    ? remappr_config_cluster_key(blob, len, &src, &nbytes)
			    : -1;

	if (found != 0 || nbytes != want) {
		return REMAPPR_CTRL_ERR_INVALID;
	}
	/* Past the header and the first table header, ascending, no overlap. */
	uint32_t floor = ps.n > 0U ? ps.e[ps.n - 1U].dst + ps.e[ps.n - 1U].len
				   : REMAPPR_BLOB_HEADER_LEN + REMAPPR_BLOB_TABLE_HDR_LEN;

	if (dst < floor || nbytes > remappr_config_store_capacity(store) ||
	    dst > remappr_config_store_capacity(store) - nbytes) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	ps.e[ps.n++] = (struct entry){.kind = kind, .src = src, .dst = dst, .len = nbytes};
	return REMAPPR_CTRL_OK;
}

uint8_t ctrl_preserve_map(struct remappr_config_store *store, const uint8_t *arg,
			  uint16_t arg_len)
{
	if (!before_chunks(store)) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	if (arg_len < 4U || (arg_len & 1U) != 0U) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	uint16_t start = rd_u16(arg);
	uint16_t k = (uint16_t)((arg_len - 2U) / 2U);

	if ((uint32_t)start + k > MAP_MAX) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	/* Unsent indices keep their number. */
	for (uint16_t i = ps.map_len; i < start; i++) {
		ps.map[i] = i;
	}
	for (uint16_t i = 0; i < k; i++) {
		ps.map[start + i] = rd_u16(&arg[2U + 2U * i]);
	}
	if (start + k > ps.map_len) {
		ps.map_len = (uint16_t)(start + k);
	}
	return REMAPPR_CTRL_OK;
}

uint8_t ctrl_preserve_calls(struct remappr_config_store *store, const uint8_t *arg,
			    uint16_t arg_len, uint8_t *data, size_t dcap,
			    uint16_t *dlen)
{
	const uint8_t *blob;
	size_t len;
	uint16_t calls[REMAPPR_CONTROL_FRAME_CAP / 2U];
	size_t cap = dcap > 1U ? (dcap - 1U) / 2U : 0U;

	if (arg_len < 2U || cap == 0U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (remappr_config_store_active(store, &blob, &len) != REMAPPR_STORE_OK) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	cap = cap < sizeof(calls) / sizeof(calls[0]) ? cap : sizeof(calls) / sizeof(calls[0]);

	int n = remappr_config_private_calls(blob, len, rd_u16(arg), calls, cap);

	if (n < 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	data[0] = (uint8_t)n;
	for (int i = 0; i < n; i++) {
		wr_u16(&data[1 + 2 * i], calls[i]);
	}
	*dlen = (uint16_t)(1 + 2 * n);
	return REMAPPR_CTRL_OK;
}

/* The carried byte for entry @p e at new-blob offset @p q. */
static uint8_t secret_byte(const uint8_t *active, const struct entry *e, uint32_t q)
{
	uint32_t i = q - e->dst;
	uint8_t step[4];

	if (e->kind != REMAPPR_SECRET_MACRO) {
		return active[e->src + i];
	}
	remappr_preserve_step(&active[e->src + (i & ~3U)], step, ps.map, ps.map_len);
	return step[i & 3U];
}

/* raw CRC of the new body with only the carried bytes set (config_preserve.h). */
static int carried_delta(const uint8_t *active, uint32_t body_end, uint32_t *out)
{
	uint32_t reg = 0U, pos = REMAPPR_BLOB_HEADER_LEN;

	for (uint8_t i = 0; i < ps.n; i++) {
		const struct entry *e = &ps.e[i];

		if (e->dst + e->len > body_end) {
			return -1;
		}
		reg = reg != 0U ? remappr_crc32_raw(reg, NULL, e->dst - pos) : 0U;
		for (uint32_t q = e->dst; q < e->dst + e->len; q++) {
			uint8_t b = secret_byte(active, e, q);

			reg = remappr_crc32_raw(reg, &b, 1U);
		}
		pos = e->dst + e->len;
	}
	*out = reg != 0U ? remappr_crc32_raw(reg, NULL, body_end - pos) : 0U;
	return 0;
}

static int merge(const uint8_t *active, uint32_t off, size_t len)
{
	if (!ps.crc_fixed) {
		uint32_t delta;

		if (off != 0U || len < REMAPPR_BLOB_HEADER_LEN) {
			return REMAPPR_STORE_ERR_STATE;
		}
		if (carried_delta(active, REMAPPR_BLOB_HEADER_LEN + rd_u32(&ps.buf[12]),
				  &delta) != 0) {
			return REMAPPR_STORE_ERR_INVALID;
		}
		wr_u32(&ps.buf[HDR_CRC_OFF], rd_u32(&ps.buf[HDR_CRC_OFF]) ^ delta);
		ps.crc_fixed = true;
	}
	for (uint8_t i = 0; i < ps.n; i++) {
		const struct entry *e = &ps.e[i];
		uint32_t lo = e->dst > off ? e->dst : off;
		uint32_t hi = e->dst + e->len < off + len ? e->dst + e->len : off + (uint32_t)len;

		for (uint32_t q = lo; q < hi; q++) {
			if (ps.buf[q - off] != 0U) {
				return REMAPPR_STORE_ERR_INVALID; /* no placeholder there */
			}
			ps.buf[q - off] = secret_byte(active, e, q);
		}
	}
	return REMAPPR_STORE_OK;
}

int ctrl_preserve_write(struct remappr_config_store *store, const uint8_t *chunk,
			size_t len)
{
	const uint8_t *active = NULL;
	size_t alen;

	if (!ps.open) {
		return remappr_config_store_stage_write(store, chunk, len);
	}
	if (!remappr_config_store_staging(store) || !base_current(store)) {
		ps.reason = REMAPPR_CTRL_ERR_CONFLICT;
		return REMAPPR_STORE_ERR_INVALID;
	}
	if (len > REMAPPR_CONTROL_FRAME_CAP) {
		return REMAPPR_STORE_ERR_SIZE;
	}
	if (ps.n > 0U && remappr_config_store_active(store, &active, &alen) != REMAPPR_STORE_OK) {
		return REMAPPR_STORE_ERR_STATE;
	}
	/* The CRC is fixed before the header is written, and a sealed chunk is
	 * shorter than the header: hold chunks until it is whole. */
	memcpy(&ps.buf[ps.hold], chunk, len);
	len += ps.hold;
	ps.hold = 0U;
	if (!ps.crc_fixed && len < REMAPPR_BLOB_HEADER_LEN) {
		ps.hold = (uint16_t)len;
		return REMAPPR_STORE_OK;
	}

	int rc = merge(active, (uint32_t)remappr_config_store_stage_offset(store), len);

	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_stage_write(store, ps.buf, len);
	}
	wipe(ps.buf, sizeof(ps.buf)); /* it held secrets */
	return rc;
}
