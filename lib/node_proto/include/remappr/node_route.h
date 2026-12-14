/*
 * Remappr node-bus short-ID allocation (architecture plan §11/§12). Pure C, no
 * kernel dependency — the (de)serializers for the ROUTE_UPDATE control payload
 * that make multi-hop input addressing work.
 *
 * Short-IDs are the 1-byte source identity stamped into every INPUT_EVENT, and
 * the join pipeline assigns them BY THE MAIN so they are globally unique across
 * the cluster (a relay that minted its own would collide with the main's). The
 * main keeps a monotonic allocator; a relay that must admit a child requests a
 * fresh id from the main and only then assigns it:
 *
 *   relay --REQUEST(origin=relay, nonce=port)--> ... --> main   (unicast, upstream)
 *   main  --GRANT(origin, nonce, short_id)------> ... --> relay (flooded down)
 *
 * The GRANT carries the requester's node-id so it can flood down the tree and
 * be matched by origin without any routing table; the nonce identifies which of
 * the relay's downstream ports the id is for. Both ride a CONTROL frame of type
 * REMAPPR_PKT_ROUTE_UPDATE, disambiguated by the leading kind byte.
 *
 * When that relayed child later departs (or a grant arrives for a request the
 * relay no longer holds), the relay hands the id back so the main can reuse it
 * and drop the node from its cluster view:
 *
 *   relay --RELEASE(origin=relay, nonce=port, short_id)--> ... --> main (upstream)
 *
 * RELEASE is append-only: firmware that predates it fails the kind check and
 * drops the frame, exactly as before (the id then stays allocated).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_ROUTE_H_
#define REMAPPR_NODE_ROUTE_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/node_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/** ROUTE_UPDATE payload kinds (the leading byte). */
// pattern-check: skip append-only wire kind on the existing ROUTE_UPDATE serde
enum remappr_route_kind {
	REMAPPR_ROUTE_REQUEST = 0, /* relay -> main: allocate a short-id  */
	REMAPPR_ROUTE_GRANT   = 1, /* main -> relay: here is the short-id */
	REMAPPR_ROUTE_RELEASE = 2, /* relay -> main: this short-id is free */
};

#define REMAPPR_ROUTE_REQUEST_WIRE 4 /* kind | origin(u16) | nonce            */
#define REMAPPR_ROUTE_GRANT_WIRE   6 /* kind | origin(u16) | nonce | short(u16) */
#define REMAPPR_ROUTE_RELEASE_WIRE 6 /* kind | origin(u16) | nonce | short(u16) */
#define REMAPPR_ROUTE_WIRE_MAX     REMAPPR_ROUTE_GRANT_WIRE

struct remappr_route_update {
	uint8_t  kind;            /**< enum remappr_route_kind */
	uint16_t origin_node_id;  /**< the requesting relay's node-id */
	uint8_t  nonce;           /**< relay-local tag (its downstream port index) */
	uint16_t short_id;        /**< GRANT/RELEASE: the id (0 in a REQUEST) */
};

/**
 * Encode @p r into @p out. Writes REMAPPR_ROUTE_REQUEST_WIRE,
 * REMAPPR_ROUTE_GRANT_WIRE or REMAPPR_ROUTE_RELEASE_WIRE bytes per r->kind.
 * @return the byte count, or a negative remappr_np_result (EINVAL on a bad
 * kind/NULL, ENOSPC if too small).
 */
int remappr_route_encode(const struct remappr_route_update *r, uint8_t *out,
			 size_t out_cap);

/**
 * Decode a ROUTE_UPDATE payload from @p in (@p len bytes) into @p r. Validates
 * the kind and that @p len matches that kind's wire size. @return REMAPPR_NP_OK
 * or a negative remappr_np_result.
 */
int remappr_route_decode(const uint8_t *in, size_t len,
			 struct remappr_route_update *r);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_ROUTE_H_ */
