/*
 * Remappr identity block encoder (see identity.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/identity.h>
#include <remappr/crc.h>

#include <errno.h>
#include <string.h>

#if REMAPPR_IDENTITY_NODES_MAX > 0
_Static_assert(REMAPPR_WIRE_ID_NODE_LEN == REMAPPR_IDENTITY_UID_MAX + 4U,
	       "node field = uid | personality | state | short_id");
#endif

struct writer {
	uint8_t *buf;
	size_t cap;
	size_t off;
	bool overflow;
};

static void put_field(struct writer *w, uint8_t type, const uint8_t *val, size_t len)
{
	if (w->off + 2U + len > w->cap) {
		w->overflow = true;
		return;
	}
	w->buf[w->off++] = type;
	w->buf[w->off++] = (uint8_t)len;
	memcpy(&w->buf[w->off], val, len);
	w->off += len;
}

/* A bit set as LE bytes up to its highest non-zero byte; nothing when zero. */
static void put_bits(struct writer *w, uint8_t type, uint32_t bits)
{
	uint8_t b[4];
	size_t len = 0;

	for (size_t i = 0; i < sizeof(b); i++) {
		b[i] = (uint8_t)(bits >> (8U * i));
		if (b[i] != 0U) {
			len = i + 1U;
		}
	}
	if (len > 0U) {
		put_field(w, type, b, len);
	}
}

static void put_le(uint8_t *dst, uint64_t v, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		dst[i] = (uint8_t)(v >> (8U * i));
	}
}

int remappr_identity_encode(const struct remappr_identity *id, uint8_t *out, size_t cap)
{
	if (id == NULL || out == NULL || id->uid_len > REMAPPR_IDENTITY_UID_MAX) {
		return -EINVAL;
	}
	if (cap < REMAPPR_WIRE_ID_HDR_LEN + REMAPPR_WIRE_ID_CRC_LEN) {
		return -ENOSPC;
	}

	out[0] = REMAPPR_WIRE_ID_MAGIC_0;
	out[1] = REMAPPR_WIRE_ID_MAGIC_1;
	out[2] = REMAPPR_WIRE_ID_MAGIC_2;
	out[3] = REMAPPR_WIRE_ID_MAGIC_3;
	out[4] = REMAPPR_WIRE_PROTO_MAJOR;
	out[5] = REMAPPR_WIRE_PROTO_MINOR;

	/* Fields go after the header; the CRC's room stays reserved at the end. */
	struct writer w = {
		.buf = out,
		.cap = cap - REMAPPR_WIRE_ID_CRC_LEN,
		.off = REMAPPR_WIRE_ID_HDR_LEN,
	};
	uint8_t tmp[8];

	put_field(&w, REMAPPR_WIRE_ID_PERSONALITY, &id->personality, 1U);
	put_bits(&w, REMAPPR_WIRE_ID_FLAGS, id->flags);
	put_bits(&w, REMAPPR_WIRE_ID_HW_CAPS, id->hw_caps);
	if (id->uid_len > 0U) {
		put_field(&w, REMAPPR_WIRE_ID_UID, id->uid, id->uid_len);
	}
	if (id->has_cluster) {
		put_le(tmp, id->cluster_id, 8U);
		put_field(&w, REMAPPR_WIRE_ID_CLUSTER, tmp, 8U);
	}
	if (id->has_fw_version) {
		put_field(&w, REMAPPR_WIRE_ID_FW_VERSION, id->fw_version, 4U);
	}
	if (id->has_config_version) {
		put_le(tmp, id->config_version, 4U);
		put_field(&w, REMAPPR_WIRE_ID_CONFIG_VERSION, tmp, 4U);
	}
#if REMAPPR_IDENTITY_NODES_MAX > 0
	if (id->node_count > REMAPPR_IDENTITY_NODES_MAX) {
		return -EINVAL;
	}
	for (size_t i = 0; i < id->node_count; i++) {
		uint8_t node[REMAPPR_WIRE_ID_NODE_LEN];

		memcpy(node, id->nodes[i].uid, REMAPPR_IDENTITY_UID_MAX);
		node[REMAPPR_IDENTITY_UID_MAX] = id->nodes[i].personality;
		node[REMAPPR_IDENTITY_UID_MAX + 1U] = id->nodes[i].state;
		put_le(&node[REMAPPR_IDENTITY_UID_MAX + 2U], id->nodes[i].short_id, 2U);
		put_field(&w, REMAPPR_WIRE_ID_NODE, node, sizeof(node));
	}
#endif

	const size_t fields = w.off - REMAPPR_WIRE_ID_HDR_LEN;

	if (w.overflow || fields > UINT8_MAX) {
		return -ENOSPC;
	}
	out[6] = (uint8_t)fields;

	put_le(&out[w.off], remappr_crc16_ccitt(out, w.off), REMAPPR_WIRE_ID_CRC_LEN);
	return (int)(w.off + REMAPPR_WIRE_ID_CRC_LEN);
}

#if REMAPPR_IDENTITY_NODES_MAX > 0
/* The end of the fields of a valid block (magic, field length, CRC checked as a
 * host checks them), or 0 when it is not one. */
static size_t fields_end(const uint8_t *block, size_t len)
{
	if (block == NULL || len < REMAPPR_WIRE_ID_HDR_LEN + REMAPPR_WIRE_ID_CRC_LEN ||
	    block[0] != REMAPPR_WIRE_ID_MAGIC_0 || block[1] != REMAPPR_WIRE_ID_MAGIC_1 ||
	    block[2] != REMAPPR_WIRE_ID_MAGIC_2 || block[3] != REMAPPR_WIRE_ID_MAGIC_3) {
		return 0;
	}

	const size_t end = REMAPPR_WIRE_ID_HDR_LEN + block[6];

	if (end + REMAPPR_WIRE_ID_CRC_LEN > len ||
	    remappr_crc16_ccitt(block, end) !=
		    (uint16_t)(block[end] | ((uint16_t)block[end + 1U] << 8))) {
		return 0;
	}
	for (size_t o = REMAPPR_WIRE_ID_HDR_LEN; o + 2U <= end; o += 2U + block[o + 1U]) {
		if (o + 2U + block[o + 1U] > end) {
			return 0;
		}
	}
	return end;
}

int remappr_identity_uid(const uint8_t *block, size_t len,
			 uint8_t uid[REMAPPR_IDENTITY_UID_MAX])
{
	const size_t end = fields_end(block, len);

	if (end == 0U || uid == NULL) {
		return -EINVAL;
	}
	for (size_t o = REMAPPR_WIRE_ID_HDR_LEN; o + 2U <= end; o += 2U + block[o + 1U]) {
		const uint8_t n = block[o + 1U];

		if (block[o] == REMAPPR_WIRE_ID_UID && n > 0U && n <= REMAPPR_IDENTITY_UID_MAX) {
			memcpy(uid, &block[o + 2U], n);
			return n;
		}
	}
	return -EINVAL;
}

int remappr_identity_read_nodes(const uint8_t *block, size_t len, uint32_t *flags,
				struct remappr_identity_node *out, size_t cap)
{
	const size_t end = fields_end(block, len);
	size_t n = 0;

	if (end == 0U || flags == NULL || (out == NULL && cap > 0U)) {
		return -EINVAL;
	}
	*flags = 0U;
	for (size_t o = REMAPPR_WIRE_ID_HDR_LEN; o + 2U <= end; o += 2U + block[o + 1U]) {
		const uint8_t *v = &block[o + 2U];
		const uint8_t vlen = block[o + 1U];

		if (block[o] == REMAPPR_WIRE_ID_FLAGS) {
			for (size_t i = 0; i < vlen && i < 4U; i++) {
				*flags |= (uint32_t)v[i] << (8U * i);
			}
		} else if (block[o] == REMAPPR_WIRE_ID_NODE &&
			   vlen >= REMAPPR_IDENTITY_UID_MAX + 2U && n < cap) {
			/* The first dongle images send no short_id (10 bytes). */
			memcpy(out[n].uid, v, REMAPPR_IDENTITY_UID_MAX);
			out[n].personality = v[REMAPPR_IDENTITY_UID_MAX];
			out[n].state = v[REMAPPR_IDENTITY_UID_MAX + 1U];
			out[n].short_id = vlen >= REMAPPR_WIRE_ID_NODE_LEN
						  ? (uint16_t)(v[10] | ((uint16_t)v[11] << 8))
						  : 0U;
			n++;
		}
	}
	return (int)n;
}
#endif
