/*
 * Remappr identity block encoder (docs/plans/usb-ids-plan.md §7/§8.2).
 *
 * The identity block lets a host recognise a Remappr device by reading alone,
 * without any VID/PID: a fixed header (magic "RMPR", protocol major/minor, field
 * length), then self-describing fields (u8 type | u8 len | value), then a CRC-16.
 * Hosts skip field types they do not know, so adding a field never breaks them.
 * Wire values live in <remappr/wire_constants.h>.
 *
 * Only what a build really has is encoded: every optional field has a presence
 * flag, and bit sets (flags, hw_caps) are trimmed to their highest set byte.
 * Pure C, no kernel dependency: unit-tested on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_IDENTITY_H_
#define REMAPPR_IDENTITY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/wire_constants.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Longest UID the block carries (remappr_node_uid is 8 bytes). */
#define REMAPPR_IDENTITY_UID_MAX 8U

#ifdef CONFIG_REMAPPR_IDENTITY_NODES
#define REMAPPR_IDENTITY_NODES_MAX CONFIG_REMAPPR_IDENTITY_NODES
#else
#define REMAPPR_IDENTITY_NODES_MAX 0
#endif

/** Room for every field this encoder knows, header and CRC included. */
#define REMAPPR_IDENTITY_MAX_LEN                                                  \
	(REMAPPR_WIRE_ID_HDR_LEN + REMAPPR_WIRE_ID_CRC_LEN +                      \
	 (2U + 1U) +                       /* personality    */                  \
	 (2U + 4U) +                       /* flags          */                  \
	 (2U + 4U) +                       /* hw_caps        */                  \
	 (2U + REMAPPR_IDENTITY_UID_MAX) + /* uid            */                  \
	 (2U + 8U) +                       /* cluster        */                  \
	 (2U + 4U) +                       /* fw version     */                  \
	 (2U + 4U) +                       /* config version */                  \
	 REMAPPR_IDENTITY_NODES_MAX * (2U + REMAPPR_WIRE_ID_NODE_LEN))

/** One node a relaying device has bonded (REMAPPR_WIRE_ID_NODE). */
struct remappr_identity_node {
	uint8_t uid[REMAPPR_IDENTITY_UID_MAX];
	uint8_t personality; /**< enum remappr_personality */
	uint8_t state;       /**< 1 << REMAPPR_WIRE_IDN_* */
	uint16_t short_id;   /**< its relay address (LIST_NODES short_id) */
};

/** What a device says about itself. Zero-initialise, then set what is known. */
struct remappr_identity {
	uint8_t personality;     /**< enum remappr_personality, always sent */
	uint32_t flags;          /**< 1 << REMAPPR_WIRE_IDF_*; 0 sends no field */
	uint32_t hw_caps;        /**< enum remappr_capability bits; 0 sends no field */
	uint8_t uid_len;         /**< 0: no UID field */
	uint8_t uid[REMAPPR_IDENTITY_UID_MAX];
	bool has_cluster;
	uint64_t cluster_id;
	bool has_fw_version;
	uint8_t fw_version[4];   /**< major, minor, patch, tweak */
	bool has_config_version;
	uint32_t config_version;
#if REMAPPR_IDENTITY_NODES_MAX > 0
	uint8_t node_count; /**< valid entries in nodes[] */
	struct remappr_identity_node nodes[REMAPPR_IDENTITY_NODES_MAX];
#endif
};

/**
 * Encode @p id into @p out.
 *
 * @return the block length (header + fields + CRC), or -EINVAL on a bad
 *         argument, or -ENOSPC if @p cap is too small.
 */
int remappr_identity_encode(const struct remappr_identity *id, uint8_t *out, size_t cap);

#if REMAPPR_IDENTITY_NODES_MAX > 0
/**
 * The UID in identity block @p block (as a node answers GET_IDENTITY), checked
 * like a host checks it: magic, field lengths, CRC.
 *
 * @return the UID length copied to @p uid (1..REMAPPR_IDENTITY_UID_MAX), or
 *         -EINVAL when the block is not valid or carries no UID.
 */
int remappr_identity_uid(const uint8_t *block, size_t len,
			 uint8_t uid[REMAPPR_IDENTITY_UID_MAX]);

/**
 * The flags and node fields of identity block @p block, checked like
 * remappr_identity_uid checks it. *@p flags gets the flag bits (0 without the
 * field); up to @p cap node fields go to @p out, the rest are skipped.
 *
 * @return node fields copied, or -EINVAL when the block is not valid.
 */
int remappr_identity_read_nodes(const uint8_t *block, size_t len, uint32_t *flags,
				struct remappr_identity_node *out, size_t cap);

/**
 * The nodes this relaying image reaches, for its identity block: a dongle's
 * bonded nodes (and their cluster members), a cluster coordinator's members.
 * Provided by the image, called whenever the block is built.
 *
 * @return entries written to @p out, at most @p cap.
 */
size_t remappr_identity_nodes(struct remappr_identity_node *out, size_t cap);
#endif

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_IDENTITY_H_ */
