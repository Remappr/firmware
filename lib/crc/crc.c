/*
 * Remappr shared CRC-8/CRC-16 (CCITT) — see lib/crc/include/remappr/crc.h. Bit-for-bit
 * replicas of Zephyr's crc8_ccitt()/crc16_ccitt() (subsys/crc) so a frame CRC'd
 * by this pure-C lib and one CRC'd by the on-target Zephyr build are identical
 * on the wire. No kernel dependency, so it is unit-tested on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/crc.h>

/* CRC-8/CCITT, nibble lookup (poly 0x07), seed REMAPPR_CRC8_SEED. */
static const uint8_t crc8_ccitt_small_table[16] = {
	0x00, 0x07, 0x0e, 0x09, 0x1c, 0x1b, 0x12, 0x15,
	0x38, 0x3f, 0x36, 0x31, 0x24, 0x23, 0x2a, 0x2d,
};

uint8_t remappr_crc8_ccitt(const uint8_t *data, size_t len)
{
	uint8_t val = REMAPPR_CRC8_SEED;

	for (size_t i = 0; i < len; i++) {
		val ^= data[i];
		val = (uint8_t)((val << 4) ^ crc8_ccitt_small_table[val >> 4]);
		val = (uint8_t)((val << 4) ^ crc8_ccitt_small_table[val >> 4]);
	}
	return val;
}

/* CRC-16/CCITT (Kermit), seed REMAPPR_CRC16_SEED. */
uint16_t remappr_crc16_ccitt(const uint8_t *data, size_t len)
{
	uint16_t seed = REMAPPR_CRC16_SEED;

	for (size_t i = 0; i < len; i++) {
		uint8_t e = (uint8_t)(seed ^ data[i]);
		uint8_t f = (uint8_t)(e ^ (e << 4));

		seed = (uint16_t)((seed >> 8) ^ ((uint16_t)f << 8) ^
				  ((uint16_t)f << 3) ^ ((uint16_t)f >> 4));
	}
	return seed;
}
