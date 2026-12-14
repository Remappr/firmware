/*
 * Radio settings (TBL_RADIO) on native_sim: an absent table sets nothing, a set
 * field decodes, a clear field reads zero whatever its bytes, out-of-range
 * values are refused, and the 8-byte wire form the SPI link shares is pinned
 * byte for byte (the client compiler's golden test checks the same bytes).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>
#include <remappr/radio_settings.h>

#include "blob_builder.h"

static struct bb b;

static int decode(const struct bb_radio *r, struct remappr_radio_settings *out)
{
	bb_init(&b);
	if (r != NULL) {
		bb_radio(&b, r);
	}
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_decode_radio(b.buf, b.len, out);
}

#define SET_ALL                                                              \
	(REMAPPR_RADIO_SET_AUTO_PAIR | REMAPPR_RADIO_SET_KEEPALIVE |         \
	 REMAPPR_RADIO_SET_INPUT_REPEATS | REMAPPR_RADIO_SET_BEACON_LOSS)

ZTEST(radio_decode, test_absent_sets_nothing)
{
	struct remappr_radio_settings out = {.set = 0xFFFF, .keepalive_ms = 7};

	zassert_equal(decode(NULL, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, 0);
	zassert_false(out.auto_pair);
	zassert_equal(out.keepalive_ms, 0);
	zassert_equal(out.beacon_loss_ms, 0);
	zassert_equal(out.input_repeats, 0);
}

ZTEST(radio_decode, test_all_fields)
{
	const struct bb_radio r = {
		.set = SET_ALL,
		.flags = REMAPPR_RADIO_FLAG_AUTO_PAIR,
		.input_repeats = 5,
		.keepalive_ms = 30,
		.beacon_loss_ms = 900,
	};
	struct remappr_radio_settings out;

	zassert_equal(decode(&r, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, SET_ALL);
	zassert_true(out.auto_pair);
	zassert_equal(out.input_repeats, 5);
	zassert_equal(out.keepalive_ms, 30);
	zassert_equal(out.beacon_loss_ms, 900);
}

ZTEST(radio_decode, test_auto_pair_off_is_a_value)
{
	/* Set with the flag clear = "auto-pair off", not "unset". */
	const struct bb_radio r = {.set = REMAPPR_RADIO_SET_AUTO_PAIR};
	struct remappr_radio_settings out;

	zassert_equal(decode(&r, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, REMAPPR_RADIO_SET_AUTO_PAIR);
	zassert_false(out.auto_pair);
}

ZTEST(radio_decode, test_clear_field_reads_zero)
{
	/* Only the keepalive is set; the other bytes hold junk a producer left,
	 * some of it out of range. */
	const struct bb_radio r = {
		.set = REMAPPR_RADIO_SET_KEEPALIVE,
		.flags = REMAPPR_RADIO_FLAG_AUTO_PAIR,
		.input_repeats = 200,
		.keepalive_ms = 60,
		.beacon_loss_ms = 3,
	};
	struct remappr_radio_settings out;

	zassert_equal(decode(&r, &out), REMAPPR_CONFIG_OK,
		      "a clear field is not range-checked");
	zassert_equal(out.keepalive_ms, 60);
	zassert_false(out.auto_pair);
	zassert_equal(out.input_repeats, 0);
	zassert_equal(out.beacon_loss_ms, 0);
}

ZTEST(radio_decode, test_out_of_range_refused)
{
	struct remappr_radio_settings out;
	const struct bb_radio cases[] = {
		{.set = REMAPPR_RADIO_SET_INPUT_REPEATS, .input_repeats = 0},
		{.set = REMAPPR_RADIO_SET_INPUT_REPEATS, .input_repeats = 9},
		{.set = REMAPPR_RADIO_SET_KEEPALIVE, .keepalive_ms = 19},
		{.set = REMAPPR_RADIO_SET_KEEPALIVE, .keepalive_ms = 1001},
		{.set = REMAPPR_RADIO_SET_BEACON_LOSS, .beacon_loss_ms = 199},
		{.set = REMAPPR_RADIO_SET_BEACON_LOSS, .beacon_loss_ms = 10001},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		zassert_equal(decode(&cases[i], &out), REMAPPR_CONFIG_ERR_BOUNDS,
			      "case %u", (unsigned int)i);
		zassert_equal(out.set, 0, "a refused table sets nothing");
	}
}

ZTEST(radio_decode, test_range_edges_accepted)
{
	struct remappr_radio_settings out;
	const struct bb_radio lo = {
		.set = SET_ALL, .input_repeats = 1, .keepalive_ms = 20,
		.beacon_loss_ms = 200,
	};
	const struct bb_radio hi = {
		.set = SET_ALL, .input_repeats = 8, .keepalive_ms = 1000,
		.beacon_loss_ms = 10000,
	};

	zassert_equal(decode(&lo, &out), REMAPPR_CONFIG_OK);
	zassert_equal(decode(&hi, &out), REMAPPR_CONFIG_OK);
}

ZTEST(radio_decode, test_short_frame_and_version)
{
	struct remappr_radio_settings out;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_RADIO, 1);
	bb_put16(&b, REMAPPR_RADIO_SET_KEEPALIVE);
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_radio(b.buf, b.len, &out),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_RADIO, 2);
	for (int i = 0; i < 8; i++) {
		bb_put8(&b, 0);
	}
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_radio(b.buf, b.len, &out),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

ZTEST(radio_decode, test_trailing_bytes_skipped)
{
	struct remappr_radio_settings out;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_RADIO, 1);
	bb_put16(&b, REMAPPR_RADIO_SET_BEACON_LOSS);
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_put16(&b, 0);
	bb_put16(&b, 1500);
	bb_put32(&b, 0xDEADBEEF); /* a later version's appended field */
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_radio(b.buf, b.len, &out),
		      REMAPPR_CONFIG_OK);
	zassert_equal(out.beacon_loss_ms, 1500);
}

/* A 12-byte table carries the S2 poll fields through the blob decoder. */
ZTEST(radio_decode, test_poll_fields_decode)
{
	struct remappr_radio_settings out;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_RADIO, 1);
	bb_put16(&b, REMAPPR_RADIO_SET_POLL | REMAPPR_RADIO_SET_POLL_LINGER);
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_put16(&b, 0);
	bb_put16(&b, 0);
	bb_put16(&b, 2);
	bb_put16(&b, 400);
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_radio(b.buf, b.len, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.poll_ms, 2);
	zassert_equal(out.poll_linger_ms, 400);
}

/* The wire form, byte for byte: set 0x003F, auto-pair, 4 repeats, 20 ms
 * keepalive, 600 ms beacon loss, 1 ms poll for 250 ms. */
static const uint8_t golden[REMAPPR_RADIO_SETTINGS_LEN] = {
	0x3F, 0x00, 0x01, 0x04, 0x14, 0x00, 0x58, 0x02, 0x01, 0x00, 0xFA, 0x00,
};

ZTEST(radio_decode, test_wire_form_golden)
{
	const struct remappr_radio_settings s = {
		.set = SET_ALL | REMAPPR_RADIO_SET_POLL | REMAPPR_RADIO_SET_POLL_LINGER,
		.auto_pair = true, .input_repeats = 4, .keepalive_ms = 20,
		.beacon_loss_ms = 600, .poll_ms = 1, .poll_linger_ms = 250,
	};
	struct remappr_radio_settings back;
	uint8_t w[REMAPPR_RADIO_SETTINGS_LEN];

	remappr_radio_settings_put(w, &s);
	zassert_mem_equal(w, golden, sizeof(golden));
	zassert_true(remappr_radio_settings_get(golden, sizeof(golden), &back));
	zassert_mem_equal(&back, &s, sizeof(s));
}

/* An older sender's 8-byte form reads with the poll fields unset, even when
 * its set mask carries their bits; anything shorter is refused. */
ZTEST(radio_decode, test_v1_form_has_no_poll_fields)
{
	struct remappr_radio_settings back;

	zassert_true(remappr_radio_settings_get(golden, REMAPPR_RADIO_SETTINGS_LEN_V1, &back));
	zassert_equal(back.set, SET_ALL);
	zassert_equal(back.beacon_loss_ms, 600);
	zassert_equal(back.poll_ms, 0);
	zassert_equal(back.poll_linger_ms, 0);
	zassert_false(remappr_radio_settings_get(golden, REMAPPR_RADIO_SETTINGS_LEN_V1 - 1U,
						 &back));
}

/* poll 0 (off) is valid; past the maxima is refused. */
ZTEST(radio_decode, test_poll_ranges)
{
	struct remappr_radio_settings s = {
		.set = REMAPPR_RADIO_SET_POLL | REMAPPR_RADIO_SET_POLL_LINGER,
	};

	zassert_true(remappr_radio_settings_valid(&s), "0 = off");
	s.poll_ms = REMAPPR_RADIO_POLL_MAX_MS + 1U;
	zassert_false(remappr_radio_settings_valid(&s));
	s.poll_ms = REMAPPR_RADIO_POLL_MAX_MS;
	s.poll_linger_ms = REMAPPR_RADIO_POLL_LINGER_MAX_MS + 1U;
	zassert_false(remappr_radio_settings_valid(&s));
}

ZTEST(radio_decode, test_put_zeroes_unset_fields)
{
	const struct remappr_radio_settings s = {
		.set = REMAPPR_RADIO_SET_INPUT_REPEATS, .auto_pair = true,
		.input_repeats = 2, .keepalive_ms = 999, .beacon_loss_ms = 999,
		.poll_ms = 9, .poll_linger_ms = 9,
	};
	const uint8_t want[REMAPPR_RADIO_SETTINGS_LEN] = {
		0x04, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	};
	uint8_t w[REMAPPR_RADIO_SETTINGS_LEN];

	remappr_radio_settings_put(w, &s);
	zassert_mem_equal(w, want, sizeof(want));
}

ZTEST(radio_decode, test_normalize)
{
	struct remappr_radio_settings out = {.set = 1};
	const struct remappr_radio_settings bad = {
		.set = REMAPPR_RADIO_SET_KEEPALIVE, .keepalive_ms = 5,
	};

	zassert_true(remappr_radio_settings_normalize(NULL, &out));
	zassert_equal(out.set, 0, "NULL means all defaults");
	zassert_false(remappr_radio_settings_normalize(&bad, &out));
	zassert_equal(out.set, 0);
}

ZTEST_SUITE(radio_decode, NULL, NULL, NULL, NULL, NULL);
