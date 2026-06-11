/*
 * Remappr config blob — TLV container codec + validator (see
 * include/remappr/config_blob.h). Pure C, fully bounds-checked so it is safe to
 * fuzz on untrusted input (§35).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>

#include <string.h>

/* ---- little-endian readers (alignment-safe) ------------------------------ */

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- CRC32 (IEEE, reflected, poly 0xEDB88320) ---------------------------- */

uint32_t remappr_crc32(const uint8_t *data, size_t len)
{
	uint32_t crc = 0xFFFFFFFFU;

	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (int b = 0; b < 8; b++) {
			uint32_t mask = (uint32_t)(-(int32_t)(crc & 1U));

			crc = (crc >> 1) ^ (0xEDB88320U & mask);
		}
	}
	return ~crc;
}

/* ---- header + framing ---------------------------------------------------- */

static void parse_header(const uint8_t *buf, struct remappr_blob_header *h)
{
	h->magic             = rd_u32(&buf[0]);
	h->schema_version    = rd_u16(&buf[4]);
	h->min_reader_version = rd_u16(&buf[6]);
	h->config_version    = rd_u32(&buf[8]);
	h->body_len          = rd_u32(&buf[12]);
	h->crc32             = rd_u32(&buf[16]);
}

int remappr_blob_validate(const uint8_t *buf, size_t len,
			  struct remappr_blob_header *out_header)
{
	struct remappr_blob_header h;

	if (buf == NULL || len < REMAPPR_BLOB_HEADER_LEN) {
		return REMAPPR_CONFIG_ERR_TRUNCATED;
	}

	parse_header(buf, &h);

	if (h.magic != REMAPPR_BLOB_MAGIC) {
		return REMAPPR_CONFIG_ERR_MAGIC;
	}
	if (h.min_reader_version > REMAPPR_BLOB_READER_VERSION) {
		return REMAPPR_CONFIG_ERR_READER_VER;
	}
	/* Body must fit within the supplied buffer. Guard the addition against
	 * overflow before comparing. */
	if (h.body_len > len - REMAPPR_BLOB_HEADER_LEN) {
		return REMAPPR_CONFIG_ERR_TRUNCATED;
	}

	const uint8_t *body = &buf[REMAPPR_BLOB_HEADER_LEN];

	/* Walk every table frame; each must stay inside the body. */
	uint32_t off = 0;

	while (off < h.body_len) {
		if (h.body_len - off < REMAPPR_BLOB_TABLE_HDR_LEN) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		uint32_t tlen = rd_u32(&body[off + 4]);

		off += REMAPPR_BLOB_TABLE_HDR_LEN;
		if (tlen > h.body_len - off) {
			return REMAPPR_CONFIG_ERR_TABLE_FRAME;
		}
		off += tlen;
	}

	if (remappr_crc32(body, h.body_len) != h.crc32) {
		return REMAPPR_CONFIG_ERR_CRC;
	}

	if (out_header != NULL) {
		*out_header = h;
	}
	return REMAPPR_CONFIG_OK;
}

/* ---- iteration ----------------------------------------------------------- */

void remappr_blob_iter_init(struct remappr_blob_iter *it, const uint8_t *buf,
			    size_t len)
{
	(void)len;
	it->body = &buf[REMAPPR_BLOB_HEADER_LEN];
	it->body_len = rd_u32(&buf[12]);
	it->offset = 0;
}

bool remappr_blob_iter_next(struct remappr_blob_iter *it, uint16_t *id,
			    uint16_t *version, const uint8_t **data,
			    uint32_t *data_len)
{
	if (it->offset + REMAPPR_BLOB_TABLE_HDR_LEN > it->body_len) {
		return false;
	}

	const uint8_t *p = &it->body[it->offset];
	uint16_t tid = rd_u16(&p[0]);
	uint16_t tver = rd_u16(&p[2]);
	uint32_t tlen = rd_u32(&p[4]);

	it->offset += REMAPPR_BLOB_TABLE_HDR_LEN;
	if (tlen > it->body_len - it->offset) {
		return false; /* defensive: validate() already ruled this out */
	}

	if (id != NULL) {
		*id = tid;
	}
	if (version != NULL) {
		*version = tver;
	}
	if (data != NULL) {
		*data = &it->body[it->offset];
	}
	if (data_len != NULL) {
		*data_len = tlen;
	}
	it->offset += tlen;
	return true;
}

bool remappr_blob_find_table(const uint8_t *buf, size_t len, uint16_t id,
			     uint16_t *version, const uint8_t **data,
			     uint32_t *data_len)
{
	struct remappr_blob_iter it;
	uint16_t tid;

	remappr_blob_iter_init(&it, buf, len);
	while (remappr_blob_iter_next(&it, &tid, version, data, data_len)) {
		if (tid == id) {
			return true;
		}
	}
	return false;
}
