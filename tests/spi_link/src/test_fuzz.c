/*
 * SPI link v2 fuzz (§35): random bytes into the decoder must never read out of
 * bounds, never accept a frame whose CRC is wrong, and every accepted frame
 * must re-encode to the exact bytes it was decoded from. Deterministic
 * xorshift so any failure reproduces.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/spi_link.h>

#include <string.h>

static uint32_t rng_state;

static uint32_t rnd(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

#define ITERS 50000

ZTEST_SUITE(spi_link_fuzz, NULL, NULL, NULL, NULL, NULL);

ZTEST(spi_link_fuzz, test_decode_random_bytes)
{
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX + 8];

	rng_state = 0xC0FFEE17U; /* constant seed — failures reproduce */
	for (int i = 0; i < ITERS; i++) {
		size_t len = rnd() % sizeof(buf);

		for (size_t j = 0; j < len; j++) {
			buf[j] = (uint8_t)rnd();
		}
		/* Bias the len field toward in-range values so the CRC path
		 * actually gets exercised, not just the E_LEN early-out. */
		if (len >= 2 && (rnd() & 1U)) {
			uint16_t pl = rnd() % (REMAPPR_SPI_LINK_MAX_PAYLOAD + 1);

			buf[0] = (uint8_t)(pl & 0xFF);
			buf[1] = (uint8_t)(pl >> 8);
		}

		struct remappr_spi_link_frame f;

		memset(&f, 0xEE, sizeof(f));
		int got = remappr_spi_link_decode(buf, len, &f);

		if (got <= 0) {
			continue; /* rejected — fine, just no OOB read */
		}

		/* Accepted: the view must be self-consistent and re-encode
		 * to the same bytes. */
		zassert_equal((size_t)got, REMAPPR_SPI_LINK_FRAME_LEN(f.len));
		zassert_true(f.len <= REMAPPR_SPI_LINK_MAX_PAYLOAD);
		if (f.len == 0) {
			zassert_is_null(f.payload);
		} else {
			zassert_equal_ptr(f.payload, &buf[REMAPPR_SPI_LINK_HDR_LEN]);
		}

		uint8_t re[REMAPPR_SPI_LINK_FRAME_MAX];
		int n = remappr_spi_link_encode(re, sizeof(re), f.type, f.seq,
						f.flags, f.payload, f.len);

		zassert_equal(n, got);
		zassert_mem_equal(re, buf, got);
	}
}
