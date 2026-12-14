// pattern-check: skip — one pure hash + one accessor declaration.
/*
 * Stable 64-bit node UID (docs/plans/universal-device-model.md §9.4): a hash of the
 * chip's whole hwinfo device id (STM32 12 bytes, nRF 8), so every chip gets a
 * unique fixed 8-byte value for HELLO, GET_PERSONALITY_MAP and the app's device
 * key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_UID_H_
#define REMAPPR_NODE_UID_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_NODE_UID_LEN 8U

/** FNV-1a 64 of @p id (pure; the UID is its little-endian bytes). */
static inline uint64_t remappr_uid_hash(const uint8_t *id, size_t len)
{
	uint64_t h = 0xcbf29ce484222325ULL;

	for (size_t i = 0; i < len; i++) {
		h ^= id[i];
		h *= 0x100000001b3ULL;
	}
	return h;
}

/**
 * This node's UID, little-endian, into @p out (subsys/remappr/node_uid). Read
 * once from hwinfo and cached. @return 0, or a negative errno when the chip
 * has no device id (@p out is then all zero: "unknown").
 */
int remappr_node_uid(uint8_t out[REMAPPR_NODE_UID_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_UID_H_ */
