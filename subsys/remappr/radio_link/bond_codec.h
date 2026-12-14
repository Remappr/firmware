/* SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception */
/*
 * On-NVS bond blob codec for the LOCAL radio link (§17 key storage at rest).
 *
 * Pure (no Zephyr/PSA dependencies) and header-only so it can be unit-tested on
 * native_sim even though radio_link.c is a board-only translation unit. The
 * blob schema is deliberately decoupled from struct layout:
 *
 *   v1: version u16 | device_type u8 | pipe u8 | addr_base[4] | addr_prefix u8 | ltk[]
 *   v2: <v1> || short_id u16 (LE)     <- the node's own RUCP §6 relay address
 *
 * A v1 blob written by older firmware is still accepted on load; its short_id
 * backfills from the persisted pipe (the direct-bond invariant short_id ==
 * pipe), and the next store upgrades the record to v2.
 */
#ifndef REMAPPR_RADIO_LINK_BOND_CODEC_H_
#define REMAPPR_RADIO_LINK_BOND_CODEC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <remappr/radio_link.h> /* struct remappr_link_bond + REMAPPR_*_LEN */

#define BOND_BLOB_LEN_V1 (2U + 1U + 1U + REMAPPR_PAIR_ADDR_LEN + 1U + \
			  REMAPPR_RADIO_LTK_LEN)
#define BOND_BLOB_LEN    (BOND_BLOB_LEN_V1 + 2U)

/* Serialize @p b into the v2 blob (always BOND_BLOB_LEN bytes). */
static inline void bond_encode(const struct remappr_link_bond *b,
			       uint8_t blob[BOND_BLOB_LEN])
{
	blob[0] = (uint8_t)(b->version & 0xFFU);
	blob[1] = (uint8_t)(b->version >> 8);
	blob[2] = b->device_type;
	blob[3] = b->link.pipe;
	memcpy(&blob[4], b->link.addr_base, REMAPPR_PAIR_ADDR_LEN);
	blob[4 + REMAPPR_PAIR_ADDR_LEN] = b->link.addr_prefix;
	memcpy(&blob[5 + REMAPPR_PAIR_ADDR_LEN], b->ltk,
	       REMAPPR_RADIO_LTK_LEN);
	blob[BOND_BLOB_LEN_V1]      = (uint8_t)(b->short_id & 0xFFU);
	blob[BOND_BLOB_LEN_V1 + 1U] = (uint8_t)(b->short_id >> 8);
}

/* Deserialize @p len bytes of @p blob into @p b. @p len is the actual stored
 * length (BOND_BLOB_LEN_V1 or BOND_BLOB_LEN); a v1 blob backfills short_id.
 * @return true iff the decoded bond is usable: its pipe is a bonded pipe
 * (REMAPPR_RADIO_PIPE_FIRST..LAST). A corrupt blob outside that range must not
 * be restored — the link core shifts by the pipe number and a pipe-0 "bond"
 * would send sealed input on the pairing address. */
static inline bool bond_decode(const uint8_t *blob, size_t len,
			       struct remappr_link_bond *b)
{
	memset(b, 0, sizeof(*b));
	b->version = (uint16_t)blob[0] | ((uint16_t)blob[1] << 8);
	b->device_type = blob[2];
	b->link.pipe = blob[3];
	memcpy(b->link.addr_base, &blob[4], REMAPPR_PAIR_ADDR_LEN);
	b->link.addr_prefix = blob[4 + REMAPPR_PAIR_ADDR_LEN];
	memcpy(b->ltk, &blob[5 + REMAPPR_PAIR_ADDR_LEN],
	       REMAPPR_RADIO_LTK_LEN);
	if (len >= BOND_BLOB_LEN) {
		b->short_id = (uint16_t)blob[BOND_BLOB_LEN_V1] |
			      ((uint16_t)blob[BOND_BLOB_LEN_V1 + 1U] << 8);
	} else {
		/* v1 blob: short_id was never stored — recover the direct-bond
		 * invariant (short_id == pipe) so we boot with a valid address. */
		b->short_id = b->link.pipe;
	}
	return b->link.pipe >= REMAPPR_RADIO_PIPE_FIRST &&
	       b->link.pipe <= REMAPPR_RADIO_PIPE_LAST;
}

#endif /* REMAPPR_RADIO_LINK_BOND_CODEC_H_ */
