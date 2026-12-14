/*
 * Remappr little-endian byte helpers — alignment-safe scalar (de)serialization
 * shared across every hand-rolled wire codec (blob, node-bus, control,
 * diagnostics, ...). All Remappr wire formats are little-endian and every field
 * is read/written byte-by-byte (never a struct cast), so these four helpers are
 * the single source of truth that used to be copy-pasted into ~15 files.
 *
 * Deliberately kernel-free (only <stdint.h>) so the pure-C library unit tests,
 * which compile these translation units without the Zephyr kernel, still build.
 * `static inline` keeps each definition private to its translation unit (no link
 * collision) and exempt from -Wunused-function when a TU uses only some of them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BYTE_ORDER_H_
#define REMAPPR_BYTE_ORDER_H_

#include <stdint.h>

/* Read a little-endian u16 from a (possibly unaligned) byte pointer. */
static inline uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Read a little-endian u32 from a (possibly unaligned) byte pointer. */
static inline uint32_t rd_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Write a little-endian u16 to a (possibly unaligned) byte pointer. */
static inline void wr_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

/* Write a little-endian u32 to a (possibly unaligned) byte pointer. */
static inline void wr_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

#endif /* REMAPPR_BYTE_ORDER_H_ */
