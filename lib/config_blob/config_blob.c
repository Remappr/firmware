/*
 * Remappr config blob — TLV container codec + validator (see
 * lib/config_blob/include/remappr/config_blob.h). Pure C, fully bounds-checked so it is safe to
 * fuzz on untrusted input (§35).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

/* ---- CRC32 (IEEE, reflected, poly 0xEDB88320) ---------------------------- */

/* Nibble table: crc32_nibble[n] is the CRC register after shifting the 4 bits
 * of n through the reflected polynomial. Two lookups per byte instead of eight
 * shift/xor rounds (~4x faster) for 64 bytes of flash — the whole-blob CRC runs
 * on every boot load and COMMIT (store validate, caps validate, decode). */
static const uint32_t crc32_nibble[16] = {
	0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
	0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
	0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
	0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU,
};

uint32_t remappr_crc32(const uint8_t *data, size_t len)
{
	uint32_t crc = 0xFFFFFFFFU;

	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		crc = (crc >> 4) ^ crc32_nibble[crc & 0x0FU];
		crc = (crc >> 4) ^ crc32_nibble[crc & 0x0FU];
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
	/* The blob is meant to be validated already, but clamp the walk to the
	 * buffer anyway: every standalone table decoder and the read-back scrubs
	 * iterate through here, and a header body_len past @p len must not walk
	 * them off the end. */
	it->offset = 0;
	if (buf == NULL || len < REMAPPR_BLOB_HEADER_LEN) {
		it->body = buf;
		it->body_len = 0U;
		return;
	}
	it->body = &buf[REMAPPR_BLOB_HEADER_LEN];
	it->body_len = rd_u32(&buf[12]);
	if (it->body_len > len - REMAPPR_BLOB_HEADER_LEN) {
		it->body_len = (uint32_t)(len - REMAPPR_BLOB_HEADER_LEN);
	}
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
