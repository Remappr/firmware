/*
 * node_proto CRC — prove the pure-C CRC-8/CCITT and CRC-16/CCITT are
 * bit-for-bit identical to Zephyr's crc8_ccitt()/crc16_ccitt(), so a frame
 * sealed by this lib and one sealed by the on-target Zephyr build agree (§12).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <zephyr/sys/crc.h>

#include <remappr/node_proto.h>

static const uint8_t empty[1];
static const uint8_t one[] = {0x5A};
static const uint8_t seq[] = {0x00, 0x01, 0x02, 0xFD, 0xFE, 0xFF, 0x11, 0x22};
static const uint8_t txt[] = "The quick brown fox jumps over the lazy dog";

#define CHECK8(buf, n)                                                          \
	zassert_equal(remappr_crc8_ccitt((buf), (n)),                          \
		      crc8_ccitt(REMAPPR_CRC8_SEED, (buf), (n)),               \
		      "crc8 mismatch for len %d", (int)(n))

#define CHECK16(buf, n)                                                         \
	zassert_equal(remappr_crc16_ccitt((buf), (n)),                         \
		      crc16_ccitt(REMAPPR_CRC16_SEED, (buf), (n)),             \
		      "crc16 mismatch for len %d", (int)(n))

ZTEST(node_proto_crc, test_crc8_matches_zephyr)
{
	CHECK8(empty, 0);
	CHECK8(one, sizeof(one));
	CHECK8(seq, sizeof(seq));
	CHECK8(txt, sizeof(txt) - 1);
}

ZTEST(node_proto_crc, test_crc16_matches_zephyr)
{
	CHECK16(empty, 0);
	CHECK16(one, sizeof(one));
	CHECK16(seq, sizeof(seq));
	CHECK16(txt, sizeof(txt) - 1);
}

ZTEST(node_proto_crc, test_crc_detects_single_bit_flip)
{
	uint8_t a[] = {0x10, 0x20, 0x30, 0x40};
	uint8_t b[] = {0x10, 0x20, 0x30, 0x41};

	zassert_not_equal(remappr_crc8_ccitt(a, 4), remappr_crc8_ccitt(b, 4));
	zassert_not_equal(remappr_crc16_ccitt(a, 4), remappr_crc16_ccitt(b, 4));
}

ZTEST_SUITE(node_proto_crc, NULL, NULL, NULL, NULL, NULL);
