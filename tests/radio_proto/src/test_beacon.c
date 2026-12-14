/*
 * Sync-beacon codec (§15/§16): round-trips, hop-table bounds, the reserved
 * pipe-0 ACK bit, and length policing. Pure logic, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

#include <string.h>

ZTEST_SUITE(radio_beacon, NULL, NULL, NULL, NULL, NULL);

static struct remappr_radio_beacon sample(uint8_t ch_count)
{
	struct remappr_radio_beacon b = {
		.flags = REMAPPR_RADIO_BEACON_PAIR_OPEN,
		.epoch_us = 0xDEADBEEFU,
		.map_gen = 7,
		.ch_count = ch_count,
		.ack_bitmap = 0xAAU, /* pipes 1,3,5,7 — bit 0 clear */
	};

	for (uint8_t i = 0; i < ch_count; i++) {
		b.channels[i] = (uint8_t)(2U + 5U * i);
	}
	return b;
}

ZTEST(radio_beacon, test_roundtrip_min_and_max_map)
{
	for (uint8_t n = REMAPPR_RADIO_HOP_MIN; n <= REMAPPR_RADIO_HOP_MAX;
	     n += (REMAPPR_RADIO_HOP_MAX - REMAPPR_RADIO_HOP_MIN)) {
		struct remappr_radio_beacon b = sample(n);
		uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX];
		int len = remappr_radio_beacon_encode(&b, wire, sizeof(wire));

		zassert_equal(len, 9 + n);

		struct remappr_radio_beacon out;

		zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len, &out),
			      REMAPPR_RP_OK);
		zassert_equal(out.flags, b.flags);
		zassert_equal(out.epoch_us, b.epoch_us);
		zassert_equal(out.map_gen, b.map_gen);
		zassert_equal(out.ch_count, n);
		zassert_mem_equal(out.channels, b.channels, n);
		zassert_equal(out.ack_bitmap, b.ack_bitmap);
	}
}

ZTEST(radio_beacon, test_hop_bounds_enforced)
{
	uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX];
	struct remappr_radio_beacon b = sample(REMAPPR_RADIO_HOP_MIN);

	b.ch_count = REMAPPR_RADIO_HOP_MIN - 1U;
	zassert_equal(remappr_radio_beacon_encode(&b, wire, sizeof(wire)),
		      REMAPPR_RP_EINVAL);
	b.ch_count = REMAPPR_RADIO_HOP_MAX + 1U;
	zassert_equal(remappr_radio_beacon_encode(&b, wire, sizeof(wire)),
		      REMAPPR_RP_EINVAL);
}

ZTEST(radio_beacon, test_pipe0_ack_bit_reserved)
{
	uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX];
	struct remappr_radio_beacon b = sample(REMAPPR_RADIO_HOP_MIN);

	b.ack_bitmap = 0x01U;
	zassert_equal(remappr_radio_beacon_encode(&b, wire, sizeof(wire)),
		      REMAPPR_RP_EINVAL);

	/* And on the wire side too. */
	b.ack_bitmap = 0x02U;

	int len = remappr_radio_beacon_encode(&b, wire, sizeof(wire));

	zassert_true(len > 0);
	wire[(size_t)len - 1] = 0x01U;

	struct remappr_radio_beacon out;

	zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len, &out),
		      REMAPPR_RP_EINVAL);
}

ZTEST(radio_beacon, test_length_policing)
{
	uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX + 1];
	struct remappr_radio_beacon b = sample(10);
	int len = remappr_radio_beacon_encode(&b, wire, sizeof(wire));
	struct remappr_radio_beacon out;

	zassert_true(len > 0);
	zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len - 1, &out),
		      REMAPPR_RP_ETOOSHORT);
	zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len + 1, &out),
		      REMAPPR_RP_ETOOLONG);

	/* Wrong type byte. */
	wire[0] = 0x55U;
	zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len, &out),
		      REMAPPR_RP_EBADTYPE);

	/* Encode into a too-small buffer. */
	zassert_equal(remappr_radio_beacon_encode(&b, wire, 9U + 9U),
		      REMAPPR_RP_ENOSPC);
}

/* Audit 2026-11 #73: a channel past the band is refused on the wire, so a
 * beacon can never put it in the hop map or the stored channel memory. */
ZTEST(radio_beacon, test_channel_out_of_band_refused)
{
	uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX];
	struct remappr_radio_beacon b = sample(REMAPPR_RADIO_HOP_MIN);
	struct remappr_radio_beacon out;
	int len = remappr_radio_beacon_encode(&b, wire, sizeof(wire));

	zassert_true(len > 0);
	wire[8] = (uint8_t)(REMAPPR_RADIO_CHANNEL_MAX + 1U);
	zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len, &out),
		      REMAPPR_RP_EINVAL);
	wire[8] = (uint8_t)REMAPPR_RADIO_CHANNEL_MAX;
	zassert_equal(remappr_radio_beacon_decode(wire, (size_t)len, &out),
		      REMAPPR_RP_OK, "the top channel itself is in band");
}
