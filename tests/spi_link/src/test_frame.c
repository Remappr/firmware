/*
 * SPI link v2 frame codec (§14): encode/decode round-trips, bounds checks,
 * CRC rejection, back-to-back stream parsing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/spi_link.h>

#include <string.h>

ZTEST_SUITE(spi_link_frame, NULL, NULL, NULL, NULL, NULL);

ZTEST(spi_link_frame, test_roundtrip_basic)
{
	const uint8_t pl[] = {0xDE, 0xAD, 0xBE, 0xEF};
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	n = remappr_spi_link_encode(buf, sizeof(buf), REMAPPR_SPI_LINK_SEND_INPUT,
				    0x11, REMAPPR_SPI_LINK_FLAG_ACK_REQ, pl,
				    sizeof(pl));
	zassert_equal(n, (int)REMAPPR_SPI_LINK_FRAME_LEN(sizeof(pl)));

	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SEND_INPUT);
	zassert_equal(f.seq, 0x11);
	zassert_equal(f.flags, REMAPPR_SPI_LINK_FLAG_ACK_REQ);
	zassert_equal(f.len, sizeof(pl));
	zassert_mem_equal(f.payload, pl, sizeof(pl));
}

ZTEST(spi_link_frame, test_empty_payload)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	n = remappr_spi_link_encode(buf, sizeof(buf), REMAPPR_SPI_LINK_PAIR_START,
				    7, 0, NULL, 0);
	zassert_equal(n, (int)REMAPPR_SPI_LINK_OVERHEAD);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_equal(f.len, 0);
	zassert_is_null(f.payload);
	zassert_equal(f.type, REMAPPR_SPI_LINK_PAIR_START);
}

ZTEST(spi_link_frame, test_max_payload)
{
	uint8_t pl[REMAPPR_SPI_LINK_MAX_PAYLOAD];
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	for (size_t i = 0; i < sizeof(pl); i++) {
		pl[i] = (uint8_t)i;
	}
	n = remappr_spi_link_encode(buf, sizeof(buf), REMAPPR_SPI_LINK_RX_FRAME,
				    0, 0, pl, sizeof(pl));
	zassert_equal(n, REMAPPR_SPI_LINK_FRAME_MAX);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_mem_equal(f.payload, pl, sizeof(pl));
}

ZTEST(spi_link_frame, test_encode_rejects_oversize)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX + 16];
	uint8_t pl[REMAPPR_SPI_LINK_MAX_PAYLOAD + 1] = {0};

	zassert_equal(remappr_spi_link_encode(buf, sizeof(buf),
					      REMAPPR_SPI_LINK_RX_FRAME, 0, 0,
					      pl, sizeof(pl)),
		      REMAPPR_SPI_LINK_E_LEN);
}

ZTEST(spi_link_frame, test_encode_rejects_small_out)
{
	const uint8_t pl[] = {1, 2, 3, 4};
	uint8_t small[REMAPPR_SPI_LINK_OVERHEAD]; /* one byte short for 4B payload */

	zassert_equal(remappr_spi_link_encode(small, sizeof(small),
					      REMAPPR_SPI_LINK_SEND_INPUT, 0, 0,
					      pl, sizeof(pl)),
		      REMAPPR_SPI_LINK_E_ARG);
}

ZTEST(spi_link_frame, test_decode_short_buffer)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	n = remappr_spi_link_encode(buf, sizeof(buf), REMAPPR_SPI_LINK_SEND_CTRL,
				    3, 0, (const uint8_t *)"hello", 5);
	/* Truncate one byte short of the full frame. */
	zassert_equal(remappr_spi_link_decode(buf, n - 1, &f),
		      REMAPPR_SPI_LINK_E_SHORT);
	/* Header alone is not enough either. */
	zassert_equal(remappr_spi_link_decode(buf, REMAPPR_SPI_LINK_HDR_LEN - 1, &f),
		      REMAPPR_SPI_LINK_E_SHORT);
}

ZTEST(spi_link_frame, test_decode_bad_len_field)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;

	memset(buf, 0, sizeof(buf));
	/* len field = MAX+1, larger than the codec ceiling. */
	uint16_t bad = REMAPPR_SPI_LINK_MAX_PAYLOAD + 1;

	buf[0] = (uint8_t)(bad & 0xFF);
	buf[1] = (uint8_t)(bad >> 8);
	zassert_equal(remappr_spi_link_decode(buf, sizeof(buf), &f),
		      REMAPPR_SPI_LINK_E_LEN);
}

ZTEST(spi_link_frame, test_decode_crc_rejected)
{
	const uint8_t pl[] = {0x10, 0x20, 0x30};
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	struct remappr_spi_link_frame f;
	int n;

	n = remappr_spi_link_encode(buf, sizeof(buf), REMAPPR_SPI_LINK_SEND_INPUT,
				    0, 0, pl, sizeof(pl));
	/* Flip one payload bit — CRC must catch it. */
	buf[REMAPPR_SPI_LINK_HDR_LEN] ^= 0x01;
	zassert_equal(remappr_spi_link_decode(buf, n, &f), REMAPPR_SPI_LINK_E_CRC);

	/* Restore, then corrupt a header byte instead. */
	buf[REMAPPR_SPI_LINK_HDR_LEN] ^= 0x01;
	buf[3] ^= 0x80; /* seq */
	zassert_equal(remappr_spi_link_decode(buf, n, &f), REMAPPR_SPI_LINK_E_CRC);
}

ZTEST(spi_link_frame, test_back_to_back_stream)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX * 3];
	struct remappr_spi_link_frame f;
	size_t off = 0;
	int n;

	n = remappr_spi_link_encode(&buf[off], sizeof(buf) - off,
				    REMAPPR_SPI_LINK_NOP, 1, 0, NULL, 0);
	off += n;
	n = remappr_spi_link_encode(&buf[off], sizeof(buf) - off,
				    REMAPPR_SPI_LINK_SEND_INPUT, 2, 0,
				    (const uint8_t *)"ab", 2);
	off += n;
	n = remappr_spi_link_encode(&buf[off], sizeof(buf) - off,
				    REMAPPR_SPI_LINK_GET_STATUS, 3, 0, NULL, 0);
	off += n;

	size_t cur = 0;
	uint8_t seqs[3];
	int idx = 0;

	while (cur < off) {
		int got = remappr_spi_link_decode(&buf[cur], off - cur, &f);

		zassert_true(got > 0);
		seqs[idx++] = f.seq;
		cur += got;
	}
	zassert_equal(idx, 3);
	zassert_equal(seqs[0], 1);
	zassert_equal(seqs[1], 2);
	zassert_equal(seqs[2], 3);
}

ZTEST(spi_link_frame, test_direction_helpers)
{
	zassert_true(remappr_spi_link_is_m2r(REMAPPR_SPI_LINK_SEND_INPUT));
	zassert_false(remappr_spi_link_is_r2m(REMAPPR_SPI_LINK_SEND_INPUT));
	zassert_true(remappr_spi_link_is_r2m(REMAPPR_SPI_LINK_RX_FRAME));
	zassert_false(remappr_spi_link_is_m2r(REMAPPR_SPI_LINK_RX_FRAME));
	/* Shared handshake opcode belongs to neither half. */
	zassert_false(remappr_spi_link_is_m2r(REMAPPR_SPI_LINK_VERSION));
	zassert_false(remappr_spi_link_is_r2m(REMAPPR_SPI_LINK_VERSION));
}
