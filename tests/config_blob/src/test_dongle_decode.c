/*
 * Dongle settings (TBL_DONGLE) and the device-type check
 * (remappr_config_check_personality) on native_sim: an absent table sets
 * nothing, a set field decodes, a clear field reads zero whatever its bytes,
 * out-of-range values and a roster horizon shorter than the failsafe are
 * refused, and a config for another device is told apart from one that names
 * none.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>

#include "blob_builder.h"

static struct bb b;

static int decode(const struct bb_dongle *d, struct remappr_dongle_settings *out)
{
	bb_init(&b);
	if (d != NULL) {
		bb_dongle(&b, d);
	}
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_decode_dongle(b.buf, b.len, out);
}

ZTEST(dongle_decode, test_absent_sets_nothing)
{
	struct remappr_dongle_settings out;

	zassert_equal(decode(NULL, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, 0);
	zassert_false(out.nkro);
	zassert_equal(out.pair_window_ms, 0);
}

ZTEST(dongle_decode, test_all_fields)
{
	const struct bb_dongle d = {
		.set = REMAPPR_DONGLE_SET_NKRO | REMAPPR_DONGLE_SET_PAIR_WINDOW |
		       REMAPPR_DONGLE_SET_PAIR_DONE_REPLAY |
		       REMAPPR_DONGLE_SET_FAILSAFE |
		       REMAPPR_DONGLE_SET_ROSTER_LIVE |
		       REMAPPR_DONGLE_SET_HID_SUBMIT,
		.flags = REMAPPR_DONGLE_FLAG_NKRO,
		.hid_submit_timeout_ms = 5,
		.pair_window_ms = 120000,
		.pair_done_replay_ms = 3000,
		.failsafe_ms = 150,
		.roster_live_ms = 2500,
	};
	struct remappr_dongle_settings out;

	zassert_equal(decode(&d, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, d.set);
	zassert_true(out.nkro);
	zassert_equal(out.hid_submit_timeout_ms, 5);
	zassert_equal(out.pair_window_ms, 120000);
	zassert_equal(out.pair_done_replay_ms, 3000);
	zassert_equal(out.failsafe_ms, 150);
	zassert_equal(out.roster_live_ms, 2500);
}

ZTEST(dongle_decode, test_clear_field_reads_zero)
{
	/* Only the failsafe is set; the other bytes hold junk a producer left. */
	const struct bb_dongle d = {
		.set = REMAPPR_DONGLE_SET_FAILSAFE,
		.flags = REMAPPR_DONGLE_FLAG_NKRO,
		.hid_submit_timeout_ms = 200,
		.pair_window_ms = 1,
		.failsafe_ms = 80,
		.roster_live_ms = 3,
	};
	struct remappr_dongle_settings out;

	zassert_equal(decode(&d, &out), REMAPPR_CONFIG_OK,
		      "a clear field is not range-checked");
	zassert_equal(out.failsafe_ms, 80);
	zassert_false(out.nkro);
	zassert_equal(out.hid_submit_timeout_ms, 0);
	zassert_equal(out.pair_window_ms, 0);
	zassert_equal(out.roster_live_ms, 0);
}

ZTEST(dongle_decode, test_out_of_range_refused)
{
	struct remappr_dongle_settings out;
	const struct bb_dongle cases[] = {
		{.set = REMAPPR_DONGLE_SET_PAIR_WINDOW, .pair_window_ms = 4999},
		{.set = REMAPPR_DONGLE_SET_PAIR_WINDOW, .pair_window_ms = 600001},
		{.set = REMAPPR_DONGLE_SET_PAIR_DONE_REPLAY,
		 .pair_done_replay_ms = 30001},
		{.set = REMAPPR_DONGLE_SET_FAILSAFE, .failsafe_ms = 49},
		{.set = REMAPPR_DONGLE_SET_FAILSAFE, .failsafe_ms = 2001},
		{.set = REMAPPR_DONGLE_SET_ROSTER_LIVE, .roster_live_ms = 99},
		{.set = REMAPPR_DONGLE_SET_HID_SUBMIT, .hid_submit_timeout_ms = 51},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		zassert_equal(decode(&cases[i], &out), REMAPPR_CONFIG_ERR_BOUNDS,
			      "case %u", (unsigned int)i);
		zassert_equal(out.set, 0, "a refused table sets nothing");
	}
}

ZTEST(dongle_decode, test_roster_shorter_than_failsafe_refused)
{
	struct remappr_dongle_settings out;
	struct bb_dongle d = {
		.set = REMAPPR_DONGLE_SET_FAILSAFE | REMAPPR_DONGLE_SET_ROSTER_LIVE,
		.failsafe_ms = 500,
		.roster_live_ms = 400,
	};

	zassert_equal(decode(&d, &out), REMAPPR_CONFIG_ERR_BOUNDS);
	d.roster_live_ms = 500;
	zassert_equal(decode(&d, &out), REMAPPR_CONFIG_OK, "equal is allowed");
}

ZTEST(dongle_decode, test_short_frame_and_version)
{
	struct remappr_dongle_settings out;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_DONGLE, 1);
	bb_put16(&b, REMAPPR_DONGLE_SET_NKRO);
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_dongle(b.buf, b.len, &out),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_DONGLE, 2);
	for (int i = 0; i < 16; i++) {
		bb_put8(&b, 0);
	}
	bb_table_end(&b);
	bb_finalize(&b, 1, 1, 1);
	zassert_equal(remappr_config_decode_dongle(b.buf, b.len, &out),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

static int check(int personality)
{
	bb_init(&b);
	if (personality >= 0) {
		bb_personality(&b, (uint8_t)personality);
	}
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_check_personality(b.buf, b.len,
						REMAPPR_PERSONALITY_DONGLE);
}

ZTEST(dongle_decode, test_check_personality)
{
	zassert_equal(check(REMAPPR_PERSONALITY_DONGLE), REMAPPR_CONFIG_OK);
	zassert_equal(check(REMAPPR_PERSONALITY_KEYBOARD_NODE),
		      REMAPPR_CONFIG_ERR_DEVICE, "a keyboard config is refused");
	zassert_equal(check(-1), REMAPPR_CONFIG_ERR_MISSING,
		      "a config that names no device is refused");
}

ZTEST_SUITE(dongle_decode, NULL, NULL, NULL, NULL, NULL);
