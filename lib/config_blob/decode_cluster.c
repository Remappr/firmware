/*
 * Remappr config blob — CLUSTER table decoder (§5.2 mode-A): the coordinator's
 * map from each node's stable hardware UID to its base in the whole-cluster
 * address space (position / encoder / pointer). Decodes the optional TBL_CLUSTER
 * table (layout documented in lib/config_blob/include/remappr/config_blob.h) into a
 * remappr_cluster_config the node-bus merge layer consults to resolve a mode-A
 * follower's raw physical positions against one cluster keymap. Pure C, fully
 * bounds-checked — the §21 final gate, unit-tested and fuzzed on native_sim.
 * Mirrors decode_mouse.c: a standalone table consumed outside the behavior
 * engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

#define TBL_VERSION_SUPPORTED 1U
#define TBL_CLUSTER_V2        2U /* adds the side map (§5.3) */

/* 26 bytes of wire-shaped fields (encoder_count sits in the old padding byte)
 * plus the host-side slider range: the pool grows by 2 bytes a node. */
_Static_assert(sizeof(struct remappr_cluster_node) == 28U,
	       "cluster node pool sizing: wire fields + slider range");

int remappr_config_decode_cluster(const uint8_t *buf, size_t len,
				  struct remappr_cluster_node *nodes,
				  uint32_t nodes_cap,
				  struct remappr_cluster_config *out_cfg)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out_cfg, 0, sizeof(*out_cfg));

	/* Optional: an absent table means no mode-A cluster is declared. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_CLUSTER, &ver, &data,
				     &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED && ver != TBL_CLUSTER_V2) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}

	const uint32_t hdr = ver == TBL_CLUSTER_V2 ? REMAPPR_CLUSTER_TBL_V2_HDR_LEN
						   : REMAPPR_CLUSTER_TBL_HDR_LEN;

	if (dlen < hdr) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	uint8_t count = data[0];
	uint8_t flags = data[1];

	/* Entries must fit both the table frame and the caller pool. */
	if ((uint32_t)count * REMAPPR_CLUSTER_NODE_WIRE > dlen - hdr) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (count > nodes_cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	const uint8_t *base = &data[hdr];

	for (uint8_t i = 0; i < count; i++) {
		const uint8_t *p = &base[(uint32_t)i * REMAPPR_CLUSTER_NODE_WIRE];
		struct remappr_cluster_node *n = &nodes[i];
		uint8_t uid_len = p[0];

		/* A uid_len that overruns the fixed UID field is malformed. */
		if (uid_len > REMAPPR_CLUSTER_UID_MAX) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		n->uid_len       = uid_len;
		memcpy(n->uid, &p[1], REMAPPR_CLUSTER_UID_MAX);
		n->encoder_count = 0U; /* not on the wire: span unknown */
		n->position_base = rd_u16(&p[1U + REMAPPR_CLUSTER_UID_MAX]);
		n->rows          = p[3U + REMAPPR_CLUSTER_UID_MAX];
		n->cols          = p[4U + REMAPPR_CLUSTER_UID_MAX];
		n->encoder_base  = rd_u16(&p[5U + REMAPPR_CLUSTER_UID_MAX]);
		n->pointer_base  = rd_u16(&p[7U + REMAPPR_CLUSTER_UID_MAX]);
	}

	out_cfg->flags      = flags;
	out_cfg->node_count = count;
	out_cfg->nodes      = count > 0U ? nodes : NULL;
	return REMAPPR_CONFIG_OK;
}

int remappr_config_decode_cluster_sides(const uint8_t *buf, size_t len,
					struct remappr_cluster_side *sides, uint8_t cap,
					uint8_t *count)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	*count = 0U;
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_CLUSTER, &ver, &data, &dlen) ||
	    ver != TBL_CLUSTER_V2) {
		return REMAPPR_CONFIG_OK; /* no side map: v1, or no cluster at all */
	}
	if (dlen < REMAPPR_CLUSTER_TBL_V2_HDR_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	const uint8_t n = data[2];
	const uint32_t off = REMAPPR_CLUSTER_TBL_V2_HDR_LEN +
			     (uint32_t)data[0] * REMAPPR_CLUSTER_NODE_WIRE;

	if (off + (uint32_t)n * REMAPPR_CLUSTER_SIDE_WIRE > dlen) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}
	if (n > cap) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}

	uint32_t positions = 0U, encoders = 0U, sliders = 0U;

	for (uint8_t i = 0; i < n; i++) {
		const uint8_t *p = &data[off + (uint32_t)i * REMAPPR_CLUSTER_SIDE_WIRE];

		sides[i] = (struct remappr_cluster_side){
			.side = p[0], .rows = p[1], .cols = p[2],
			.encoder_count = p[3], .slider_count = p[4],
		};
		/* Ascending and unique, so a lookup's running sum is the base. */
		if (p[0] == 0xFFU || (i > 0U && p[0] <= sides[i - 1U].side)) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
		positions += (uint32_t)p[1] * p[2];
		encoders += p[3];
		sliders += p[4];
	}
	if (positions > UINT16_MAX || encoders > UINT8_MAX + 1U || sliders > UINT8_MAX) {
		return REMAPPR_CONFIG_ERR_BOUNDS;
	}
	*count = n;
	return REMAPPR_CONFIG_OK;
}

bool remappr_cluster_side_range(const struct remappr_cluster_side *sides, uint8_t count,
				uint8_t side, struct remappr_cluster_side_range *out)
{
	*out = (struct remappr_cluster_side_range){0};
	for (uint8_t i = 0; i < count; i++) {
		const struct remappr_cluster_side *s = &sides[i];

		if (s->side == side) {
			out->position_span = (uint16_t)(s->rows * s->cols);
			out->encoder_count = s->encoder_count;
			out->slider_count = s->slider_count;
			return true;
		}
		out->position_base += (uint16_t)(s->rows * s->cols);
		out->encoder_base += s->encoder_count;
		out->slider_base += s->slider_count;
	}
	return false;
}

int remappr_config_decode_cluster_psk(const uint8_t *buf, size_t len,
				      uint8_t out[REMAPPR_CLUSTER_PSK_LEN],
				      bool *present)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	memset(out, 0, REMAPPR_CLUSTER_PSK_LEN);
	*present = false;

	/* Optional: an absent table means the cluster runs unauthenticated. */
	if (!remappr_blob_find_table(buf, len, REMAPPR_TBL_CLUSTER_SEC, &ver,
				     &data, &dlen)) {
		return REMAPPR_CONFIG_OK;
	}
	if (ver != TBL_VERSION_SUPPORTED) {
		return REMAPPR_CONFIG_ERR_TABLE_VER;
	}
	if (dlen < REMAPPR_CLUSTER_PSK_LEN) {
		return REMAPPR_CONFIG_ERR_TABLE_FRAME;
	}

	/* Copy exactly the key; trailing reserved bytes (future rotation id, etc.)
	 * are ignored, keeping the table append-only forward-compatible. */
	memcpy(out, data, REMAPPR_CLUSTER_PSK_LEN);
	/* An all-zero key is a blanked one (CONFIG_SYNC serves it so, F7): no key. */
	for (size_t i = 0; i < REMAPPR_CLUSTER_PSK_LEN; i++) {
		if (out[i] != 0U) {
			*present = true;
		}
	}
	return REMAPPR_CONFIG_OK;
}

/* §6 N5b: zero the cluster PSK inside a chunk of the active blob before it is
 * handed to a host.
 *
 * READ_CONFIG_CHUNK is an OPEN, unsealed verb — any host that can reach the
 * control interface may read the active blob back — and the PSK is what
 * authenticates §6 election and roster messages. Handing it out in the clear
 * would let a reader forge them. §17 already scrubs private macro bodies on this
 * exact path; the key is at least as sensitive, so it gets the same treatment.
 *
 * @p data holds blob bytes [@p off, @p off + @p n). The table HEADER is left
 * intact, so a host still learns that the cluster is authenticated (and the blob
 * still frames correctly) — only the key bytes are hidden. Safe to call in place.
 */
void remappr_config_redact_cluster_psk(const uint8_t *blob, size_t blob_len,
				       uint32_t off, uint8_t *data, size_t n)
{
	struct remappr_blob_iter it;
	const uint8_t *tbl;
	uint32_t dlen;
	uint16_t id;
	uint64_t win_lo, win_hi;

	if (blob == NULL || data == NULL || n == 0U) {
		return;
	}
	win_lo = (uint64_t)off;
	win_hi = (uint64_t)off + (uint64_t)n;

	/* EVERY TBL_CLUSTER_SEC, not just the first: the validator admits a
	 * duplicate table id and the decoder honors only the first, but a second
	 * (shadow) key is still blob bytes a host could read back. */
	remappr_blob_iter_init(&it, blob, blob_len);
	while (remappr_blob_iter_next(&it, &id, NULL, &tbl, &dlen)) {
		if (id != REMAPPR_TBL_CLUSTER_SEC) {
			continue;
		}
		/* Hide the WHOLE payload, not just the first PSK_LEN bytes: the
		 * table is append-only (a future rotation id or second key lands
		 * in the same payload), and a scrubber that only knew about
		 * today's field would leak tomorrow's. */
		uint64_t a = (uint64_t)(uintptr_t)(tbl - blob);
		uint64_t b = a + (uint64_t)dlen;
		uint64_t lo = a > win_lo ? a : win_lo;
		uint64_t hi = b < win_hi ? b : win_hi;

		for (uint64_t q = lo; q < hi; q++) {
			data[(size_t)(q - win_lo)] = 0U;
		}
	}
}

const struct remappr_cluster_node *remappr_cluster_find(
	const struct remappr_cluster_config *cfg,
	const uint8_t *uid, uint8_t uid_len)
{
	if (cfg == NULL || uid == NULL || cfg->nodes == NULL ||
	    uid_len == 0U || uid_len > REMAPPR_CLUSTER_UID_MAX) {
		return NULL;
	}
	for (uint8_t i = 0; i < cfg->node_count; i++) {
		const struct remappr_cluster_node *n = &cfg->nodes[i];

		if (n->uid_len == uid_len && memcmp(n->uid, uid, uid_len) == 0) {
			return n;
		}
	}
	return NULL;
}

enum remappr_cluster_resolve_status remappr_cluster_resolve_node(
	const struct remappr_cluster_node *node,
	uint16_t local_pos, uint16_t *abs_pos_out)
{
	if (node == NULL) {
		return REMAPPR_CLUSTER_RESOLVE_NO_NODE;
	}

	/* The node's local key space is rows*cols; a position outside it is a
	 * foreign or malformed event (§5.2 drop). rows,cols are u8 so the product
	 * fits u16, but the sum below can overflow it, so widen for both checks. */
	uint32_t span = (uint32_t)node->rows * node->cols;

	if (local_pos >= span) {
		return REMAPPR_CLUSTER_RESOLVE_OOB;
	}

	uint32_t abs = (uint32_t)node->position_base + local_pos;

	if (abs > UINT16_MAX) {
		return REMAPPR_CLUSTER_RESOLVE_OOB;
	}

	*abs_pos_out = (uint16_t)abs;
	return REMAPPR_CLUSTER_RESOLVE_OK;
}

enum remappr_cluster_resolve_status remappr_cluster_resolve(
	const struct remappr_cluster_config *cfg,
	const uint8_t *uid, uint8_t uid_len,
	uint16_t local_pos, uint16_t *abs_pos_out)
{
	/* Find + resolve_node: the UID lookup then the identical bound/base math.
	 * A missing node maps to NO_NODE inside resolve_node (NULL -> NO_NODE). */
	return remappr_cluster_resolve_node(
		remappr_cluster_find(cfg, uid, uid_len), local_pos, abs_pos_out);
}

/* pattern-check: skip pure allocator beside find/resolve/validate */
enum remappr_cluster_place_status remappr_cluster_place(
	struct remappr_cluster_config *cfg, uint8_t nodes_cap,
	const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
	uint16_t num_positions, uint16_t floor,
	const struct remappr_cluster_node **out_node)
{
	uint32_t span = (uint32_t)rows * cols;

	if (cfg == NULL || cfg->nodes == NULL || uid == NULL || uid_len == 0U ||
	    uid_len > REMAPPR_CLUSTER_UID_MAX || span == 0U) {
		/* Nothing to key on, nowhere to put it, or a node with no keys —
		 * a declaration this coarse cannot address anything. */
		return REMAPPR_CLUSTER_PLACE_EINVAL;
	}

	const struct remappr_cluster_node *found = remappr_cluster_find(cfg, uid, uid_len);

	if (found != NULL) {
		if (out_node != NULL) {
			*out_node = found;
		}
		return REMAPPR_CLUSTER_PLACE_PRESENT; /* a re-join keeps its range */
	}
	if (cfg->node_count >= nodes_cap) {
		return REMAPPR_CLUSTER_PLACE_FULL;
	}

	/* FIRST FIT from the floor up: walk the claimed ranges in address order and
	 * take the first gap the node fits in, else the space above the highest
	 * range. Filling gaps is what makes swapping modules sustainable — an
	 * unplaced node (@ref remappr_cluster_unplace) leaves a hole that the next
	 * one of its size reclaims, instead of the address space only ever growing.
	 * The chosen range still cannot overlap a live one, so the map stays
	 * disjoint by construction and needs no re-validation pass.
	 *
	 * O(n^2) over a pool of a handful of nodes, and only at join. */
	uint32_t cursor = floor;
	bool moved;

	do {
		moved = false;
		for (uint8_t i = 0; i < cfg->node_count; i++) {
			const struct remappr_cluster_node *n = &cfg->nodes[i];
			uint32_t base = n->position_base;
			uint32_t end = base + (uint32_t)n->rows * n->cols;

			/* Overlaps the candidate range [cursor, cursor+span)? Slide past
			 * it and re-check the rest — a later entry may now collide. */
			if (base < cursor + span && cursor < end) {
				cursor = end;
				moved = true;
			}
		}
	} while (moved);

	/* The §21 keymap-fit gate, applied to one range instead of a whole map:
	 * every key this node forwards must land in a cell the coordinator's
	 * cluster keymap actually has. (u16-bounded too — cursor + span is widened
	 * above, and num_positions is itself a u16, so a fit implies no wrap.) */
	if (cursor + span > num_positions) {
		return REMAPPR_CLUSTER_PLACE_NO_SPACE;
	}

	struct remappr_cluster_node *n = &cfg->nodes[cfg->node_count];

	memset(n, 0, sizeof(*n));
	n->uid_len       = uid_len;
	memcpy(n->uid, uid, uid_len);
	n->position_base = (uint16_t)cursor;
	n->rows          = rows;
	n->cols          = cols;
	/* encoder_base / pointer_base stay 0: those address spaces are not placed
	 * until the mouse/encoder forward path lands. */

	cfg->node_count++;
	if (out_node != NULL) {
		*out_node = n;
	}
	return REMAPPR_CLUSTER_PLACE_OK;
}

bool remappr_cluster_place_encoders(struct remappr_cluster_config *cfg,
				    struct remappr_cluster_node *node,
				    uint16_t encoder_count, uint16_t num_encoders,
				    uint16_t floor)
{
	if (cfg == NULL || cfg->nodes == NULL || node == NULL) {
		return false;
	}
	if (encoder_count == 0U) {
		return true; /* nothing to place — a node with keys but no encoders */
	}
	if (encoder_count > UINT8_MAX) {
		return false; /* the engine's encoder index space is u8 */
	}

	/* First fit in the ENCODER index space, mirroring the position pass: slide
	 * past any live range the candidate overlaps and re-check, since sliding
	 * may collide with a range considered earlier. A node placed here records
	 * its count, so its whole [base, base + count) range is known. A statically
	 * mapped node (TBL_CLUSTER) carries only a base — its span is not on the
	 * wire — so it is taken to occupy at least that one index; base 0 with no
	 * count is a node holding no encoder range, which never blocks. */
	uint32_t cursor = floor;
	bool moved;

	do {
		moved = false;
		for (uint8_t i = 0; i < cfg->node_count; i++) {
			const struct remappr_cluster_node *n = &cfg->nodes[i];
			uint32_t span = n->encoder_count;

			if (n == node) {
				continue;
			}
			if (span == 0U) {
				if (n->encoder_base == 0U) {
					continue; /* holds no encoder range */
				}
				span = 1U; /* static map: only its base is known */
			}

			uint32_t base = n->encoder_base;
			uint32_t end = base + span;

			if (base < cursor + encoder_count && cursor < end) {
				cursor = end;
				moved = true;
			}
		}
	} while (moved);

	if (cursor + encoder_count > num_encoders) {
		return false;
	}
	node->encoder_base = (uint16_t)cursor;
	node->encoder_count = (uint8_t)encoder_count;
	return true;
}

enum remappr_cluster_resolve_status remappr_cluster_resolve_encoder(
	const struct remappr_cluster_node *node,
	uint16_t local_index, uint16_t *abs_index_out)
{
	if (node == NULL) {
		return REMAPPR_CLUSTER_RESOLVE_NO_NODE;
	}
	/* A placed node's range is known: an index past it would alias the next
	 * node's encoders, so it drops instead. */
	if (node->encoder_count != 0U && local_index >= node->encoder_count) {
		return REMAPPR_CLUSTER_RESOLVE_OOB;
	}

	uint32_t abs = (uint32_t)node->encoder_base + local_index;

	if (abs > UINT16_MAX) {
		return REMAPPR_CLUSTER_RESOLVE_OOB;
	}
	*abs_index_out = (uint16_t)abs;
	return REMAPPR_CLUSTER_RESOLVE_OK;
}

bool remappr_cluster_place_sliders(struct remappr_cluster_config *cfg,
				   struct remappr_cluster_node *node,
				   uint8_t slider_count, uint16_t num_sliders, uint8_t floor)
{
	if (cfg == NULL || cfg->nodes == NULL || node == NULL) {
		return false;
	}
	if (slider_count == 0U) {
		return true; /* nothing to place */
	}

	/* First fit, as for encoders; only placed nodes hold a slider range (the
	 * TBL_CLUSTER wire carries none), so every range here is fully known. */
	uint32_t cursor = floor;
	bool moved;

	do {
		moved = false;
		for (uint8_t i = 0; i < cfg->node_count; i++) {
			const struct remappr_cluster_node *n = &cfg->nodes[i];
			const uint32_t end = (uint32_t)n->slider_base + n->slider_count;

			if (n == node || n->slider_count == 0U) {
				continue;
			}
			if (n->slider_base < cursor + slider_count && cursor < end) {
				cursor = end;
				moved = true;
			}
		}
	} while (moved);

	if (cursor + slider_count > num_sliders || cursor + slider_count > UINT8_MAX + 1U) {
		return false;
	}
	node->slider_base = (uint8_t)cursor;
	node->slider_count = slider_count;
	return true;
}

enum remappr_cluster_resolve_status remappr_cluster_resolve_slider(
	const struct remappr_cluster_node *node, uint8_t local_rank, uint8_t *abs_out)
{
	if (node == NULL) {
		return REMAPPR_CLUSTER_RESOLVE_NO_NODE;
	}
	if (local_rank >= node->slider_count) {
		return REMAPPR_CLUSTER_RESOLVE_OOB;
	}
	*abs_out = (uint8_t)(node->slider_base + local_rank);
	return REMAPPR_CLUSTER_RESOLVE_OK;
}

/* pattern-check: skip the release half of remappr_cluster_place */
bool remappr_cluster_unplace(struct remappr_cluster_config *cfg,
			     const uint8_t *uid, uint8_t uid_len)
{
	if (cfg == NULL || cfg->nodes == NULL || uid == NULL || uid_len == 0U ||
	    uid_len > REMAPPR_CLUSTER_UID_MAX) {
		return false;
	}

	for (uint8_t i = 0; i < cfg->node_count; i++) {
		if (cfg->nodes[i].uid_len != uid_len ||
		    memcmp(cfg->nodes[i].uid, uid, uid_len) != 0) {
			continue;
		}
		/* Compact: shift the tail down so node_count stays the live count and
		 * the pool has no holes to skip. Order carries no meaning — placement
		 * scans by address, not by index — so a plain shift is safe. */
		for (uint8_t j = i; j + 1U < cfg->node_count; j++) {
			cfg->nodes[j] = cfg->nodes[j + 1U];
		}
		cfg->node_count--;
		memset(&cfg->nodes[cfg->node_count], 0,
		       sizeof(cfg->nodes[cfg->node_count]));
		return true;
	}
	return false;
}

enum remappr_cluster_validate_status remappr_cluster_validate(
	const struct remappr_cluster_config *cfg,
	uint16_t num_positions, uint8_t *bad_node_out)
{
	if (cfg == NULL || cfg->nodes == NULL) {
		return REMAPPR_CLUSTER_VALIDATE_OK;
	}

	for (uint8_t i = 0; i < cfg->node_count; i++) {
		const struct remappr_cluster_node *a = &cfg->nodes[i];

		/* rows,cols are u8 so the product fits u16; base+span can overflow it,
		 * so widen. An empty node (rows*cols == 0) occupies no positions — it
		 * can neither overrun the keymap nor overlap a peer. */
		uint32_t a_span = (uint32_t)a->rows * a->cols;

		if (a_span == 0U) {
			continue;
		}

		uint32_t a_end = (uint32_t)a->position_base + a_span;

		/* Every key the node forwards must land in a keymap cell, else
		 * remappr_cluster_resolve yields a position the engine cannot hold. */
		if (a_end > num_positions) {
			if (bad_node_out != NULL) {
				*bad_node_out = i;
			}
			return REMAPPR_CLUSTER_VALIDATE_OOB;
		}

		/* Ranges must be disjoint: an overlap maps two followers' keys onto the
		 * same cluster cells. [a,b) and [c,d) overlap iff a < d && c < b.
		 * O(n^2) over a handful of nodes (bounded by the roster). */
		for (uint8_t j = 0; j < i; j++) {
			const struct remappr_cluster_node *b = &cfg->nodes[j];
			uint32_t b_span = (uint32_t)b->rows * b->cols;

			if (b_span == 0U) {
				continue;
			}

			uint32_t b_end = (uint32_t)b->position_base + b_span;

			if (a->position_base < b_end && b->position_base < a_end) {
				if (bad_node_out != NULL) {
					*bad_node_out = i; /* the later of the pair */
				}
				return REMAPPR_CLUSTER_VALIDATE_OVERLAP;
			}
		}
	}
	return REMAPPR_CLUSTER_VALIDATE_OK;
}

/* Reflected CRC32 register (0xEDB88320) from 0, no final inversion: CRC32 is
 * affine, so crc(A) ^ crc(B) == raw(A ^ B) for equal-length bodies. */
static uint32_t crc32_raw_byte(uint32_t reg, uint8_t b)
{
	reg ^= b;
	for (int k = 0; k < 8; k++) {
		reg = (reg >> 1) ^ (0xEDB88320U & (0U - (reg & 1U)));
	}
	return reg;
}

uint32_t remappr_config_key_view_crc(const uint8_t *blob, size_t len)
{
	struct remappr_blob_iter it;
	const uint8_t *tbl;
	uint32_t dlen;
	uint16_t id;
	uint32_t reg = 0U;
	size_t pos = 0U; /* next body byte the register has not seen; 0 = not started */

	if (blob == NULL || len < REMAPPR_BLOB_HEADER_LEN) {
		return 0U;
	}
	const uint32_t real = rd_u32(&blob[16]);
	const size_t end = REMAPPR_BLOB_HEADER_LEN + rd_u32(&blob[12]);

	remappr_blob_iter_init(&it, blob, len);
	while (remappr_blob_iter_next(&it, &id, NULL, &tbl, &dlen)) {
		const size_t a = (size_t)(tbl - blob);

		if (id != REMAPPR_TBL_CLUSTER_SEC || dlen == 0U || a + dlen > end) {
			continue;
		}
		for (; pos != 0U && pos < a; pos++) {
			reg = crc32_raw_byte(reg, 0U); /* unchanged bytes between keys */
		}
		for (size_t q = a; q < a + dlen; q++) {
			reg = crc32_raw_byte(reg, blob[q]);
		}
		pos = a + dlen;
	}
	for (; pos != 0U && pos < end; pos++) {
		reg = crc32_raw_byte(reg, 0U);
	}
	return real ^ reg;
}

void remappr_config_splice_cluster_psk(uint8_t *blob, size_t len, const uint8_t *own,
				       size_t own_len)
{
	const uint8_t *src, *dst;
	uint32_t slen, dlen;
	uint16_t ver;
	bool any = false;

	if (!remappr_blob_find_table(own, own_len, REMAPPR_TBL_CLUSTER_SEC, &ver, &src,
				     &slen) ||
	    !remappr_blob_find_table(blob, len, REMAPPR_TBL_CLUSTER_SEC, &ver, &dst, &dlen) ||
	    slen != dlen) {
		return;
	}
	for (uint32_t i = 0; i < slen; i++) {
		any |= src[i] != 0U;
	}
	if (!any) {
		return;
	}
	memcpy((uint8_t *)dst, src, slen);
	uint32_t crc = remappr_crc32(&blob[REMAPPR_BLOB_HEADER_LEN],
				     rd_u32(&blob[12]));

	blob[16] = (uint8_t)crc;
	blob[17] = (uint8_t)(crc >> 8);
	blob[18] = (uint8_t)(crc >> 16);
	blob[19] = (uint8_t)(crc >> 24);
}
