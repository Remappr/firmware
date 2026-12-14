// Pattern check: no GoF pattern (-) — rejected — a pure header-only codec, modelled on radio_link bond_codec.h
/*
 * The ESB peer bond (docs/plans/universal-device-model.md §8.4, D6): one record both
 * halves of a peer pair keep under settings key "remappr/peer/bond", whichever
 * role paired. The mini-hub (coordinator) and the device link (follower) both
 * read and write it, so the halves swap roles without pairing again: the hub
 * runs on the bond's pipe address, not on addresses from its own chip id.
 *
 * Pure (no Zephyr) and header-only so native_sim tests it.
 *
 *   v1: format u8 = 1 | version u16 | pipe u8 | addr_base[4] | addr_prefix u8 |
 *       ltk[16] | short_id u16 | member_type u8 | member_id[6]       (LE)
 *
 * member_type / member_id describe the half that paired as the member.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PEER_BOND_H_
#define REMAPPR_PEER_BOND_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <remappr/dongle_hub.h>
#include <remappr/radio_link.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_PEER_BOND_KEY    "remappr/peer/bond"
#define REMAPPR_PEER_BOND_TREE   "remappr/peer"
#define REMAPPR_PEER_BOND_FORMAT 1U
#define REMAPPR_PEER_BOND_LEN                                                              \
	(1U + 2U + 1U + REMAPPR_PAIR_ADDR_LEN + 1U + REMAPPR_RADIO_LTK_LEN + 2U + 1U +     \
	 REMAPPR_PAIR_DEVICE_ID_LEN)

struct remappr_peer_bond {
	uint16_t version;              /**< negotiated §36 protocol version */
	struct remappr_pair_link link; /**< pipe + ESB address */
	uint8_t ltk[REMAPPR_RADIO_LTK_LEN];
	uint16_t short_id;
	uint8_t member_type;           /**< enum remappr_radio_device_type */
	uint8_t member_id[REMAPPR_PAIR_DEVICE_ID_LEN];
};

static inline void remappr_peer_bond_encode(const struct remappr_peer_bond *b,
					    uint8_t blob[REMAPPR_PEER_BOND_LEN])
{
	uint8_t *p = blob;

	*p++ = REMAPPR_PEER_BOND_FORMAT;
	*p++ = (uint8_t)(b->version & 0xFFU);
	*p++ = (uint8_t)(b->version >> 8);
	*p++ = b->link.pipe;
	memcpy(p, b->link.addr_base, REMAPPR_PAIR_ADDR_LEN);
	p += REMAPPR_PAIR_ADDR_LEN;
	*p++ = b->link.addr_prefix;
	memcpy(p, b->ltk, REMAPPR_RADIO_LTK_LEN);
	p += REMAPPR_RADIO_LTK_LEN;
	*p++ = (uint8_t)(b->short_id & 0xFFU);
	*p++ = (uint8_t)(b->short_id >> 8);
	*p++ = b->member_type;
	memcpy(p, b->member_id, REMAPPR_PAIR_DEVICE_ID_LEN);
}

/** @return true when @p blob is a v1 record whose pipe is a bonded pipe; @p b
 *  is zeroed otherwise (a pipe-0 bond would send sealed input on the pairing
 *  address). */
static inline bool remappr_peer_bond_decode(const uint8_t *blob, size_t len,
					    struct remappr_peer_bond *b)
{
	const uint8_t *p = blob;

	memset(b, 0, sizeof(*b));
	if (len != REMAPPR_PEER_BOND_LEN || p[0] != REMAPPR_PEER_BOND_FORMAT) {
		return false;
	}
	p++;
	b->version = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
	p += 2;
	b->link.pipe = *p++;
	memcpy(b->link.addr_base, p, REMAPPR_PAIR_ADDR_LEN);
	p += REMAPPR_PAIR_ADDR_LEN;
	b->link.addr_prefix = *p++;
	memcpy(b->ltk, p, REMAPPR_RADIO_LTK_LEN);
	p += REMAPPR_RADIO_LTK_LEN;
	b->short_id = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
	p += 2;
	b->member_type = *p++;
	memcpy(b->member_id, p, REMAPPR_PAIR_DEVICE_ID_LEN);
	if (b->link.pipe < REMAPPR_RADIO_PIPE_FIRST || b->link.pipe > REMAPPR_RADIO_PIPE_LAST) {
		memset(b, 0, sizeof(*b));
		return false;
	}
	return true;
}

/* ---- the device link's view (follower) ---------------------------------- */

static inline void remappr_peer_bond_from_link(const struct remappr_link_bond *l,
					       const uint8_t own_id[REMAPPR_PAIR_DEVICE_ID_LEN],
					       struct remappr_peer_bond *b)
{
	memset(b, 0, sizeof(*b));
	b->version = l->version;
	b->link = l->link;
	memcpy(b->ltk, l->ltk, REMAPPR_RADIO_LTK_LEN);
	b->short_id = l->short_id;
	b->member_type = l->device_type;
	memcpy(b->member_id, own_id, REMAPPR_PAIR_DEVICE_ID_LEN);
}

static inline void remappr_peer_bond_to_link(const struct remappr_peer_bond *b,
					     uint8_t own_type, struct remappr_link_bond *l)
{
	memset(l, 0, sizeof(*l));
	l->version = b->version;
	l->device_type = own_type;
	l->link = b->link;
	memcpy(l->ltk, b->ltk, REMAPPR_RADIO_LTK_LEN);
	l->short_id = b->short_id;
}

/* ---- the mini-hub's view (coordinator) ---------------------------------- */

static inline void remappr_peer_bond_from_hub(const struct remappr_hub_bond *h,
					      const uint8_t base[REMAPPR_PAIR_ADDR_LEN],
					      uint8_t prefix, uint16_t version,
					      struct remappr_peer_bond *b)
{
	memset(b, 0, sizeof(*b));
	b->version = version;
	b->link.pipe = h->pipe;
	memcpy(b->link.addr_base, base, REMAPPR_PAIR_ADDR_LEN);
	b->link.addr_prefix = prefix;
	memcpy(b->ltk, h->ltk, REMAPPR_RADIO_LTK_LEN);
	b->short_id = h->short_id;
	b->member_type = h->device_type;
	memcpy(b->member_id, h->device_id, REMAPPR_PAIR_DEVICE_ID_LEN);
}

static inline void remappr_peer_bond_to_hub(const struct remappr_peer_bond *b,
					    struct remappr_hub_bond *h)
{
	memset(h, 0, sizeof(*h));
	h->pipe = b->link.pipe;
	h->device_type = b->member_type;
	memcpy(h->ltk, b->ltk, REMAPPR_RADIO_LTK_LEN);
	h->short_id = b->short_id;
	memcpy(h->device_id, b->member_id, REMAPPR_PAIR_DEVICE_ID_LEN);
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PEER_BOND_H_ */
