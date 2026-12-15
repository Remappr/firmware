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

/** Room for every field this encoder knows, header and CRC included. */
#define REMAPPR_IDENTITY_MAX_LEN                                                  \
	(REMAPPR_WIRE_ID_HDR_LEN + REMAPPR_WIRE_ID_CRC_LEN +                      \
	 (2U + 1U) +                       /* personality    */                  \
	 (2U + 4U) +                       /* flags          */                  \
	 (2U + 4U) +                       /* hw_caps        */                  \
	 (2U + REMAPPR_IDENTITY_UID_MAX) + /* uid            */                  \
	 (2U + 8U) +                       /* cluster        */                  \
	 (2U + 4U) +                       /* fw version     */                  \
	 (2U + 4U))                        /* config version */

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
};

/**
 * Encode @p id into @p out.
 *
 * @return the block length (header + fields + CRC), or -EINVAL on a bad
 *         argument, or -ENOSPC if @p cap is too small.
 */
int remappr_identity_encode(const struct remappr_identity *id, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_IDENTITY_H_ */
