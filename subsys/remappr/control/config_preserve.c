/*
 * Protected-data helpers (behavior-editing plan v3 §5). See config_preserve.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_preserve.h>
#include <remappr/config_blob.h>
#include <remappr/behavior_table.h>
#include <remappr/byte_order.h>

#include <string.h>

#define MACRO_V2       2U
#define MACRO_HDR_V2   4U /* u16 num_steps | u8 flags | u8 reserved */
#define STEP_LEN       4U
#define HDR_CRC_OFF    16U

/* Walk one TBL_MACRO v2 payload; call @p fn for each private body. */
static void walk_macros(const uint8_t *blob, const uint8_t *tbl, uint32_t dlen,
			remappr_secret_fn fn, void *user)
{
	uint32_t p = 2U;
	uint16_t count;

	if (dlen < 2U) {
		return;
	}
	count = rd_u16(tbl);
	for (uint16_t i = 0; i < count; i++) {
		if (dlen - p < MACRO_HDR_V2) {
			return;
		}
		uint32_t body = (uint32_t)rd_u16(&tbl[p]) * STEP_LEN;
		uint8_t flags = tbl[p + 2U];

		p += MACRO_HDR_V2;
		if (body > dlen - p) {
			return;
		}
		if ((flags & REMAPPR_MACRO_FLAG_PRIVATE) && body > 0U) {
			fn(user, REMAPPR_SECRET_MACRO, (uint32_t)(&tbl[p] - blob), body);
		}
		p += body;
	}
}

void remappr_config_secret_walk(const uint8_t *blob, size_t len,
				remappr_secret_fn fn, void *user)
{
	struct remappr_blob_iter it;
	const uint8_t *tbl;
	uint32_t dlen;
	uint16_t id, ver;

	if (blob == NULL || len < REMAPPR_BLOB_HEADER_LEN) {
		return;
	}
	remappr_blob_iter_init(&it, blob, len);
	while (remappr_blob_iter_next(&it, &id, &ver, &tbl, &dlen)) {
		if (id == REMAPPR_TBL_MACRO && ver >= MACRO_V2) {
			walk_macros(blob, tbl, dlen, fn, user);
		} else if (id == REMAPPR_TBL_CLUSTER_SEC && dlen > 0U) {
			fn(user, REMAPPR_SECRET_KEY, (uint32_t)(tbl - blob), dlen);
		}
	}
}

struct scan {
	const uint8_t *blob;
	bool any;
	bool blanked;
};

static void scan_cb(void *user, uint8_t kind, uint32_t off, uint32_t len)
{
	struct scan *s = user;
	bool zero = true;

	(void)kind;
	for (uint32_t i = 0; i < len && zero; i++) {
		zero = s->blob[off + i] == 0U;
	}
	s->any = true;
	s->blanked = s->blanked || zero;
}

bool remappr_config_has_secret(const uint8_t *blob, size_t len)
{
	struct scan s = {.blob = blob};

	remappr_config_secret_walk(blob, len, scan_cb, &s);
	return s.any;
}

bool remappr_config_has_blanked_secret(const uint8_t *blob, size_t len)
{
	struct scan s = {.blob = blob};

	remappr_config_secret_walk(blob, len, scan_cb, &s);
	return s.blanked;
}

uint32_t remappr_crc32_raw(uint32_t reg, const uint8_t *data, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		reg ^= data != NULL ? data[i] : 0U;
		for (uint8_t b = 0; b < 8U; b++) {
			reg = (reg >> 1) ^ (0xEDB88320U & (0U - (reg & 1U)));
		}
	}
	return reg;
}

/* raw() over the body with only the secret bytes kept, the rest zero. */
struct delta {
	const uint8_t *blob;
	uint32_t reg;
	uint32_t pos; /* blob-absolute */
};

static void delta_cb(void *user, uint8_t kind, uint32_t off, uint32_t len)
{
	struct delta *d = user;

	(void)kind;
	/* reg stays 0 across leading zeros, so skip them. */
	d->reg = d->reg != 0U ? remappr_crc32_raw(d->reg, NULL, off - d->pos) : 0U;
	d->reg = remappr_crc32_raw(d->reg, &d->blob[off], len);
	d->pos = off + len;
}

uint32_t remappr_config_view_crc(const uint8_t *blob, size_t len)
{
	struct delta d = {.blob = blob, .pos = REMAPPR_BLOB_HEADER_LEN};

	if (blob == NULL || len < REMAPPR_BLOB_HEADER_LEN) {
		return 0U;
	}
	uint32_t real = rd_u32(&blob[HDR_CRC_OFF]);
	uint32_t end = REMAPPR_BLOB_HEADER_LEN + rd_u32(&blob[12]);

	remappr_config_secret_walk(blob, len, delta_cb, &d);
	if (d.reg != 0U && end > d.pos) {
		d.reg = remappr_crc32_raw(d.reg, NULL, end - d.pos);
	}
	return real ^ d.reg;
}

void remappr_config_redact_header_crc(const uint8_t *blob, size_t len,
				      uint32_t off, uint8_t *data, size_t n)
{
	uint8_t crc[4];

	if (data == NULL || n == 0U || off >= HDR_CRC_OFF + 4U ||
	    (uint64_t)off + n <= HDR_CRC_OFF || !remappr_config_has_secret(blob, len)) {
		return;
	}
	wr_u32(crc, remappr_config_view_crc(blob, len));
	for (uint32_t i = 0; i < 4U; i++) {
		uint32_t a = HDR_CRC_OFF + i;

		if (a >= off && a < off + n) {
			data[a - off] = crc[i];
		}
	}
}

/* The first TBL_MACRO and its header width, or false. */
static bool first_macros(const uint8_t *blob, size_t len, const uint8_t **tbl,
			 uint32_t *dlen, uint16_t *ver)
{
	return blob != NULL && len >= REMAPPR_BLOB_HEADER_LEN &&
	       remappr_blob_find_table(blob, len, REMAPPR_TBL_MACRO, ver, tbl, dlen) &&
	       *dlen >= 2U;
}

int remappr_config_private_macro(const uint8_t *blob, size_t len, uint16_t idx,
				 uint32_t *off, uint32_t *nbytes)
{
	const uint8_t *tbl;
	uint32_t dlen, p = 2U;
	uint16_t ver;

	if (!first_macros(blob, len, &tbl, &dlen, &ver) || ver < MACRO_V2 ||
	    idx >= rd_u16(tbl)) {
		return -1;
	}
	for (uint16_t i = 0;; i++) {
		if (dlen - p < MACRO_HDR_V2) {
			return -1;
		}
		uint32_t body = (uint32_t)rd_u16(&tbl[p]) * STEP_LEN;
		uint8_t flags = tbl[p + 2U];

		p += MACRO_HDR_V2;
		if (body > dlen - p) {
			return -1;
		}
		if (i == idx) {
			if (!(flags & REMAPPR_MACRO_FLAG_PRIVATE)) {
				return -1;
			}
			*off = (uint32_t)(&tbl[p] - blob);
			*nbytes = body;
			return 0;
		}
		p += body;
	}
}

int remappr_config_cluster_key(const uint8_t *blob, size_t len, uint32_t *off,
			       uint32_t *nbytes)
{
	const uint8_t *tbl;
	uint32_t dlen;

	if (blob == NULL || len < REMAPPR_BLOB_HEADER_LEN ||
	    !remappr_blob_find_table(blob, len, REMAPPR_TBL_CLUSTER_SEC, NULL, &tbl,
				     &dlen) ||
	    dlen == 0U) {
		return -1;
	}
	*off = (uint32_t)(tbl - blob);
	*nbytes = dlen;
	return 0;
}

struct match {
	uint8_t kind;
	uint32_t off;
	uint32_t len;
	bool hit;
};

static void match_cb(void *user, uint8_t kind, uint32_t off, uint32_t len)
{
	struct match *m = user;

	m->hit = m->hit || (kind == m->kind && off == m->off && len == m->len);
}

bool remappr_config_is_secret_region(const uint8_t *blob, size_t len,
				     uint8_t kind, uint32_t off, uint32_t nbytes)
{
	struct match m = {.kind = kind, .off = off, .len = nbytes};

	remappr_config_secret_walk(blob, len, match_cb, &m);
	return m.hit;
}

int remappr_config_private_calls(const uint8_t *blob, size_t len, uint16_t idx,
				 uint16_t *out, size_t cap)
{
	uint32_t off, nbytes;
	size_t n = 0;

	if (remappr_config_private_macro(blob, len, idx, &off, &nbytes) != 0) {
		return -1;
	}
	for (uint32_t s = 0; s < nbytes; s += STEP_LEN) {
		if (blob[off + s] != REMAPPR_MACRO_CALL) {
			continue;
		}
		uint16_t t = rd_u16(&blob[off + s + 2U]);
		size_t at = 0;

		while (at < n && out[at] < t) {
			at++;
		}
		if ((at < n && out[at] == t) || n == cap) {
			continue; /* already listed, or no room left */
		}
		memmove(&out[at + 1U], &out[at], (n - at) * sizeof(out[0]));
		out[at] = t;
		n++;
	}
	return (int)n;
}

void remappr_preserve_step(const uint8_t in[4], uint8_t out[4],
			   const uint16_t *map, size_t map_len)
{
	memcpy(out, in, STEP_LEN);
	if (in[0] != REMAPPR_MACRO_CALL || map == NULL) {
		return;
	}
	uint16_t t = rd_u16(&in[2]);

	if (t >= map_len) {
		return;
	}
	if (map[t] == REMAPPR_PRESERVE_MAP_DELETED) {
		out[0] = REMAPPR_MACRO_WAIT; /* WAIT 0: a no-op of the same length */
		out[1] = 0U;
		out[2] = 0U;
		out[3] = 0U;
		return;
	}
	out[2] = (uint8_t)map[t];
	out[3] = (uint8_t)(map[t] >> 8);
}
