/*
 * Unit tests for the shared CRC-8/CRC-16 CCITT codec (lib/crc).
 *
 * lib/crc is the single source of truth for the frame check on every Remappr
 * wire format (node_proto USART bus, spi_link split-tier link), and its header
 * promises bit-compatibility with Zephyr's crc8_ccitt()/crc16_ccitt(). A drift
 * here silently corrupts every framed message, so this pins the implementation
 * to the canonical CRC parameters with check values derived INDEPENDENTLY of the
 * implementation (a from-scratch bitwise reference, cross-checked against the
 * published CRC-16/KERMIT catalog check value 0x2189 for "123456789").
 *
 * Runs on native_sim — the codec is kernel-free flat-buffer math.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/crc.h>

#include <zephyr/ztest.h>

/* The standard CRC catalog check string. */
static const uint8_t check_str[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

/* Independent reference: a textbook bit-at-a-time CRC, a wholly different shape
 * from lib/crc's nibble-table / Kermit-fold loops, so agreement validates the
 * production code rather than a copy of it. */
static uint8_t ref_crc8(const uint8_t *d, size_t n)
{
	uint8_t crc = REMAPPR_CRC8_SEED; /* poly 0x07, MSB-first, non-reflected */

	for (size_t i = 0; i < n; i++) {
		crc ^= d[i];
		for (int b = 0; b < 8; b++) {
			crc = (crc & 0x80U) ? (uint8_t)((crc << 1) ^ 0x07U)
					    : (uint8_t)(crc << 1);
		}
	}
	return crc;
}

static uint16_t ref_crc16(const uint8_t *d, size_t n)
{
	uint16_t crc = REMAPPR_CRC16_SEED; /* Kermit: reflected poly, LSB-first */

	for (size_t i = 0; i < n; i++) {
		crc ^= d[i];
		for (int b = 0; b < 8; b++) {
			crc = (crc & 1U) ? (uint16_t)((crc >> 1) ^ 0x8408U)
					 : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

/* Canonical check values, independently computed + standard-confirmed. */
ZTEST(crc, test_crc8_canonical_vectors)
{
	const uint8_t b0[] = {0x00};
	const uint8_t bff[] = {0xFF};
	const uint8_t deadbeef[] = {0xDE, 0xAD, 0xBE, 0xEF};

	zassert_equal(remappr_crc8_ccitt(check_str, 0), 0xFFU, "empty == seed 0xFF");
	zassert_equal(remappr_crc8_ccitt(check_str, sizeof(check_str)), 0xFBU,
		      "CRC-8/CCITT(0xFF) of \"123456789\"");
	zassert_equal(remappr_crc8_ccitt(b0, sizeof(b0)), 0xF3U);
	zassert_equal(remappr_crc8_ccitt(bff, sizeof(bff)), 0x00U);
	zassert_equal(remappr_crc8_ccitt(deadbeef, sizeof(deadbeef)), 0x1BU);
}

ZTEST(crc, test_crc16_canonical_vectors)
{
	const uint8_t b0[] = {0x00};
	const uint8_t bff[] = {0xFF};
	const uint8_t deadbeef[] = {0xDE, 0xAD, 0xBE, 0xEF};

	zassert_equal(remappr_crc16_ccitt(check_str, 0), 0x0000U, "empty == seed 0");
	/* 0x2189 is the published CRC-16/KERMIT check value. */
	zassert_equal(remappr_crc16_ccitt(check_str, sizeof(check_str)), 0x2189U,
		      "CRC-16/KERMIT of \"123456789\"");
	zassert_equal(remappr_crc16_ccitt(b0, sizeof(b0)), 0x0000U);
	zassert_equal(remappr_crc16_ccitt(bff, sizeof(bff)), 0x0F78U);
	zassert_equal(remappr_crc16_ccitt(deadbeef, sizeof(deadbeef)), 0x1915U);
}

/* The production codec must agree with the from-scratch bitwise reference across
 * a deterministic byte sweep (every length 0..255, content = a simple PRNG), so
 * the table/fold optimizations are pinned to the spec for arbitrary input. */
ZTEST(crc, test_matches_bitwise_reference_sweep)
{
	uint8_t buf[256];
	uint32_t lcg = 0x1234567U;

	for (size_t i = 0; i < sizeof(buf); i++) {
		lcg = lcg * 1103515245U + 12345U;
		buf[i] = (uint8_t)(lcg >> 16);
	}

	for (size_t n = 0; n <= sizeof(buf); n++) {
		zassert_equal(remappr_crc8_ccitt(buf, n), ref_crc8(buf, n),
			      "crc8 mismatch at len %zu", n);
		zassert_equal(remappr_crc16_ccitt(buf, n), ref_crc16(buf, n),
			      "crc16 mismatch at len %zu", n);
	}
}

/* Error-detection sanity: a single-bit flip anywhere must change the CRC (the
 * whole point of the frame check). */
ZTEST(crc, test_detects_single_bit_flips)
{
	uint8_t buf[8] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
	uint8_t base8 = remappr_crc8_ccitt(buf, sizeof(buf));
	uint16_t base16 = remappr_crc16_ccitt(buf, sizeof(buf));

	for (size_t i = 0; i < sizeof(buf); i++) {
		for (int bit = 0; bit < 8; bit++) {
			buf[i] ^= (uint8_t)(1U << bit);
			zassert_not_equal(remappr_crc8_ccitt(buf, sizeof(buf)),
					  base8, "crc8 missed flip @%zu.%d", i,
					  bit);
			zassert_not_equal(remappr_crc16_ccitt(buf, sizeof(buf)),
					  base16, "crc16 missed flip @%zu.%d",
					  i, bit);
			buf[i] ^= (uint8_t)(1U << bit); /* restore */
		}
	}
}

/* Order sensitivity: CRC is not a commutative checksum — swapping two bytes
 * must change it (guards against an accidental sum-style regression). */
ZTEST(crc, test_order_sensitive)
{
	const uint8_t ab[] = {0x01, 0x02};
	const uint8_t ba[] = {0x02, 0x01};

	zassert_not_equal(remappr_crc8_ccitt(ab, 2), remappr_crc8_ccitt(ba, 2));
	zassert_not_equal(remappr_crc16_ccitt(ab, 2), remappr_crc16_ccitt(ba, 2));
}

ZTEST_SUITE(crc, NULL, NULL, NULL, NULL, NULL);
