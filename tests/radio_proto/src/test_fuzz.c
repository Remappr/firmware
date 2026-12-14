/*
 * radio_proto fuzz (§35): random bytes into the parsers must never read out
 * of bounds or return inconsistent views, and every accepted packet must
 * round-trip. Deterministic xorshift so failures reproduce.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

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

ZTEST_SUITE(radio_fuzz, NULL, NULL, NULL, NULL, NULL);

ZTEST(radio_fuzz, test_parse_random_packets)
{
	uint8_t buf[REMAPPR_RADIO_PKT_MAX + 8];

	rng_state = 0xC0FFEE01U;
	for (int i = 0; i < ITERS; i++) {
		size_t len = rnd() % sizeof(buf);

		for (size_t j = 0; j < len; j++) {
			buf[j] = (uint8_t)rnd();
		}
		/* Bias half the runs toward valid report types so the deep
		 * paths get traffic too. */
		if (len > 0 && (rnd() & 1U)) {
			buf[0] = (uint8_t)(1U + rnd() % 6U);
		}

		struct remappr_radio_view v;

		memset(&v, 0xEE, sizeof(v));
		if (remappr_radio_parse(buf, len, &v) == REMAPPR_RP_OK) {
			/* An accepted view must be internally consistent and
			 * inside the buffer. */
			int mic = remappr_radio_mic_len(v.report);

			zassert_true(mic >= 0);
			zassert_equal(v.payload_off, REMAPPR_RADIO_HDR_LEN);
			zassert_equal(v.mic_off, v.payload_off + v.payload_len);
			zassert_equal((size_t)v.mic_off + (size_t)mic, len);
		}
	}
}

ZTEST(radio_fuzz, test_beacon_random)
{
	uint8_t buf[REMAPPR_RADIO_BEACON_WIRE_MAX + 8];

	rng_state = 0xBEAC0402U;
	for (int i = 0; i < ITERS; i++) {
		size_t len = rnd() % sizeof(buf);

		for (size_t j = 0; j < len; j++) {
			buf[j] = (uint8_t)rnd();
		}
		if (len > 0 && (rnd() & 1U)) {
			buf[0] = REMAPPR_RADIO_BEACON_TYPE;
		}
		if (len > 7 && (rnd() & 1U)) {
			buf[7] = (uint8_t)(REMAPPR_RADIO_HOP_MIN +
					   rnd() % (REMAPPR_RADIO_HOP_MAX -
						    REMAPPR_RADIO_HOP_MIN + 1U));
		}

		struct remappr_radio_beacon b;

		if (remappr_radio_beacon_decode(buf, len, &b) == REMAPPR_RP_OK) {
			/* Accepted beacons re-encode to the identical bytes. */
			uint8_t out[REMAPPR_RADIO_BEACON_WIRE_MAX];
			int olen = remappr_radio_beacon_encode(&b, out,
							       sizeof(out));

			zassert_equal(olen, (int)len);
			zassert_mem_equal(out, buf, len);
		}
	}
}

ZTEST(radio_fuzz, test_build_parse_roundtrip_random)
{
	static const uint8_t types[] = {
		REMAPPR_RADIO_REPORT_KBD_STATE, REMAPPR_RADIO_REPORT_MOUSE,
		REMAPPR_RADIO_REPORT_CONSUMER,  REMAPPR_RADIO_REPORT_SYSTEM,
		REMAPPR_RADIO_REPORT_CTRL,      REMAPPR_RADIO_REPORT_PAIR,
	};
	uint8_t payload[REMAPPR_RADIO_CTRL_MAX];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];

	rng_state = 0x5EED0403U;
	for (int i = 0; i < ITERS; i++) {
		uint8_t type = types[rnd() % ARRAY_SIZE(types)];
		uint8_t seq = (uint8_t)rnd();
		size_t plen;

		switch (type) {
		case REMAPPR_RADIO_REPORT_KBD_STATE:
			plen = REMAPPR_RADIO_KBD_PAYLOAD;
			break;
		case REMAPPR_RADIO_REPORT_MOUSE:
			plen = REMAPPR_RADIO_MOUSE_PAYLOAD;
			break;
		case REMAPPR_RADIO_REPORT_CONSUMER:
			plen = REMAPPR_RADIO_CONSUMER_PAYLOAD;
			break;
		case REMAPPR_RADIO_REPORT_SYSTEM:
			plen = REMAPPR_RADIO_SYSTEM_PAYLOAD;
			break;
		case REMAPPR_RADIO_REPORT_CTRL:
			plen = rnd() % (REMAPPR_RADIO_CTRL_MAX + 1U);
			break;
		default:
			plen = rnd() % (REMAPPR_RADIO_PAIR_MAX + 1U);
			break;
		}
		for (size_t j = 0; j < plen; j++) {
			payload[j] = (uint8_t)rnd();
		}

		struct remappr_radio_view v;
		int len = remappr_radio_build(type, seq, payload, plen, pkt,
					      sizeof(pkt), NULL);

		zassert_true(len > 0);
		zassert_equal(remappr_radio_parse(pkt, (size_t)len, &v),
			      REMAPPR_RP_OK);
		zassert_equal(v.report, type);
		zassert_equal(v.seq, seq);
		zassert_equal(v.payload_len, (uint16_t)plen);
		zassert_mem_equal(&pkt[v.payload_off], payload, plen);
	}
}
