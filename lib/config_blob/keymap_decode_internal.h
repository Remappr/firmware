/*
 * Remappr config blob — keymap decoder INTERNAL declarations (not a public API).
 *
 * The keymap decoder is split across translation units by blob table for
 * navigability: keymap_decode.c is the framework (the
 * remappr_config_decode_keymap orchestrator, the shared BEHAVIOR/SUBS record
 * decoder, and the cross-table reference validators), and each optional table
 * gets its own decode_<table>.c. Every per-table decoder loses its `static` and
 * is declared here with a `kmd_` prefix so the generic decode_* names do not
 * leak into the firmware's global symbol namespace (the radio_link/behavior
 * split idiom). No file-scope state anywhere — every decoder writes into the
 * caller-owned remappr_config_pools; a NULL backing array (check-only decode,
 * remappr_config_check_keymap) means check the bounds and write nothing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONFIG_BLOB_KEYMAP_DECODE_INTERNAL_H_
#define REMAPPR_CONFIG_BLOB_KEYMAP_DECODE_INTERNAL_H_

#include <remappr/config_blob.h>

/* Every keymap table except TBL_MACRO carries table_version 1 (the MACRO table
 * has its own v1/v2 scheme, local to decode_macros.c). */
#define TBL_VERSION_SUPPORTED 1U

/* ---- per-table decoders (decode_<table>.c) -------------------------------- */
int kmd_decode_alt_repeat(const uint8_t *buf, size_t len, struct remappr_keymap *km);
int kmd_decode_macros(const uint8_t *buf, size_t len,
		      const struct remappr_config_pools *pools,
		      uint16_t *out_count);
int kmd_decode_combos(const uint8_t *buf, size_t len,
		      const struct remappr_config_pools *pools,
		      uint16_t num_behaviors, uint16_t num_positions,
		      const bool *direct, uint8_t *out_count);
int kmd_decode_conditionals(const uint8_t *buf, size_t len,
			    const struct remappr_config_pools *pools,
			    uint16_t num_layers, uint8_t *out_count);
int kmd_decode_key_overrides(const uint8_t *buf, size_t len,
			     const struct remappr_config_pools *pools,
			     uint16_t num_layers, uint8_t *out_count);
int kmd_decode_leaders(const uint8_t *buf, size_t len,
		       const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint8_t *out_count);
int kmd_decode_encoders(const uint8_t *buf, size_t len,
			const struct remappr_config_pools *pools,
			uint16_t num_behaviors, uint8_t *out_count);
int kmd_decode_sliders(const uint8_t *buf, size_t len,
		       const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint8_t *out_count);
/* One wire output behavior index (0xFFFF = none -> REMAPPR_BH_NONE) resolved
 * against the decoded BEHAVIOR pool, shared by the encoder and slider tables. */
int kmd_resolve_output(const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint16_t idx,
		       struct remappr_behavior *out);
int kmd_decode_poshold(const uint8_t *buf, size_t len,
		       const struct remappr_config_pools *pools,
		       uint16_t num_behaviors, uint16_t num_positions);

#endif /* REMAPPR_CONFIG_BLOB_KEYMAP_DECODE_INTERNAL_H_ */
