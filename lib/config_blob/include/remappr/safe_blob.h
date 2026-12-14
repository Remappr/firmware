/*
 * Remappr compiled-in recovery (safe) config blob (§G, Phase G).
 *
 * The "safe" slot of the §14 config-slot model: a minimal, always-valid RMBC
 * blob linked into the firmware that the safe-mode path loads when a stored
 * config keeps the device from booting. It decodes to a tiny single-layer
 * keymap — enough to prove the engine is alive, type a couple of keys, and jump
 * to the bootloader — while the recovery personality keeps control_usb up so a
 * host can push a fresh config (the real recovery path). Unlike a stored config
 * it is read-only and can never be over-budget or capability-mismatched for any
 * board, so it is the dependable fallback when everything else fails validation.
 *
 * It is built once into a static buffer (the CRC32 over the body makes a
 * hand-maintained const literal fragile), so it is pure and native_sim-testable:
 * the test decodes it through the same final gate the real config takes
 * (validate → decode_keymap → budget) to guarantee the recovery image is sound.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SAFE_BLOB_H_
#define REMAPPR_SAFE_BLOB_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Dimensions of the recovery keymap (exposed for diagnostics / test sizing). */
#define REMAPPR_SAFE_BLOB_NUM_LAYERS    1U
#define REMAPPR_SAFE_BLOB_NUM_POSITIONS 4U
#define REMAPPR_SAFE_BLOB_NUM_BEHAVIORS 4U

/**
 * Return the compiled-in recovery blob and its length. Always returns a valid,
 * decodable RMBC blob (built on first call; subsequent calls return the same
 * bytes). @p len must be non-NULL.
 */
const uint8_t *remappr_safe_blob(size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SAFE_BLOB_H_ */
