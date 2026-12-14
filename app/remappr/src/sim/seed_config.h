/*
 * Seed config blob for the cluster_sim config-replication demo (§19). The
 * designated main loads this authoritative blob at boot; the join pipeline then
 * replicates it hop-by-hop down the line so every follower converges on the
 * same (config_version, crc32). Only built when config-sync is enabled.
 *
 * This stands in for the §21 TypeScript compiler's output: a minimal but
 * structurally valid RMBC container (header + one LAYER table) so the dual-slot
 * store accepts it and the on-wire replication is exercised end-to-end.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_SEED_CONFIG_H_
#define REMAPPR_CLUSTER_SEED_CONFIG_H_

#include <stddef.h>
#include <stdint.h>

/**
 * Build the demo seed blob into @p buf (must hold >= 36 bytes) with the given
 * monotonic @p config_version. Returns the blob length, or 0 on overflow.
 */
size_t seed_config_build(uint8_t *buf, size_t cap, uint32_t config_version);

#endif /* REMAPPR_CLUSTER_SEED_CONFIG_H_ */
