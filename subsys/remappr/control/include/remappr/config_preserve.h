/*
 * Protected-data helpers for config read-back and guarded writes
 * (behavior-editing plan v3 §5 "Private data and whole-config writes").
 *
 * A config blob can hold two kinds of secret the control read path never
 * returns: the step bytes of a PRIVATE macro (TBL_MACRO v2, §17) and the
 * cluster key (TBL_CLUSTER_SEC, §6 N5b). These helpers find those regions,
 * compute the CRC a host sees for the redacted view, and carry secrets into a
 * new blob on the device. Pure C over an already-validated blob; no Zephyr.
 *
 * CRC32 is affine: for equal-length bodies A and B,
 * crc(A) ^ crc(B) == raw(A ^ B), where raw() runs the register from 0 with no
 * final inversion. So the CRC of a body with some bytes replaced follows from
 * the old CRC and the replaced bytes alone, without a second pass over flash.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONFIG_PRESERVE_H_
#define REMAPPR_CONFIG_PRESERVE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Secret kinds (also the PRESERVE_ADD wire kind). */
#define REMAPPR_SECRET_MACRO 1U /* a PRIVATE macro's step bytes   */
#define REMAPPR_SECRET_KEY   2U /* a TBL_CLUSTER_SEC payload      */

/** Called for each secret region, in blob order (blob-absolute offsets). */
typedef void (*remappr_secret_fn)(void *user, uint8_t kind, uint32_t off,
				  uint32_t len);

/** Visit every secret region the read path blanks: every PRIVATE macro body in
 *  every TBL_MACRO v2 table and every TBL_CLUSTER_SEC payload. Empty bodies are
 *  skipped. */
void remappr_config_secret_walk(const uint8_t *blob, size_t len,
				remappr_secret_fn fn, void *user);

/** True if the blob holds at least one secret byte. */
bool remappr_config_has_secret(const uint8_t *blob, size_t len);

/** True if a secret region is all zero: a redacted read-back replayed as a
 *  config. Such a blob would replace a secret with zeros. */
bool remappr_config_has_blanked_secret(const uint8_t *blob, size_t len);

/** Continue a raw CRC32 register (reflected 0xEDB88320, no init, no final
 *  inversion) over @p n bytes of @p data, or of zeros when @p data is NULL. */
uint32_t remappr_crc32_raw(uint32_t reg, const uint8_t *data, size_t n);

/** The body CRC32 of the redacted view (what READ_CONFIG_CHUNK returns). Equal
 *  to the header CRC when the blob holds no secret. */
uint32_t remappr_config_view_crc(const uint8_t *blob, size_t len);

/** In a read-back chunk @p data = blob bytes [@p off, @p off + @p n): replace
 *  the header CRC with the view CRC when the blob holds a secret. The real CRC
 *  is a linear function of the secret bits and would leak 32 of them. */
void remappr_config_redact_header_crc(const uint8_t *blob, size_t len,
				      uint32_t off, uint8_t *data, size_t n);

/** Macro @p idx of the FIRST TBL_MACRO (the one the decoder runs). Returns 0
 *  with its step bytes' blob offset and length when it is PRIVATE, -1 if it is
 *  absent or not private. */
int remappr_config_private_macro(const uint8_t *blob, size_t len, uint16_t idx,
				 uint32_t *off, uint32_t *nbytes);

/** The first TBL_CLUSTER_SEC payload. Returns 0, or -1 if absent/empty. */
int remappr_config_cluster_key(const uint8_t *blob, size_t len, uint32_t *off,
			       uint32_t *nbytes);

/** True if [@p off, @p off + @p nbytes) is exactly one secret region of
 *  @p kind in @p blob, so bytes placed there stay hidden on read-back. */
bool remappr_config_is_secret_region(const uint8_t *blob, size_t len,
				     uint8_t kind, uint32_t off, uint32_t nbytes);

/** The macros a PRIVATE macro @p idx (first TBL_MACRO) calls: distinct indices,
 *  ascending, at most @p cap. Returns the count, or -1 if @p idx is not a
 *  private macro. Reveals no op, usage, delay or position. */
int remappr_config_private_calls(const uint8_t *blob, size_t len, uint16_t idx,
				 uint16_t *out, size_t cap);

/** No new index for a deleted macro (PRESERVE_MAP). */
#define REMAPPR_PRESERVE_MAP_DELETED 0xFFFFU

/** Copy one 4-byte macro step @p in to @p out, renumbering a CALL target
 *  through @p map (old -> new; @p map_len entries). A call to a deleted macro
 *  becomes WAIT 0, which does nothing and keeps the body's length. A target
 *  past the map is kept. */
void remappr_preserve_step(const uint8_t in[4], uint8_t out[4],
			   const uint16_t *map, size_t map_len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONFIG_PRESERVE_H_ */
