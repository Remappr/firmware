/*
 * Update settings (TBL_UPDATE) on native_sim: an absent table sets nothing,
 * set fields decode, clear fields are not range-checked, out-of-range values
 * and unknown checks are refused, and a short or newer table is refused.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>

#include "blob_builder.h"

static struct bb b;

static int decode_raw(uint16_t ver, const uint8_t *t, size_t n,
		      struct remappr_update_settings *out)
{
	bb_init(&b);
	if (t != NULL) {
		bb_table_begin(&b, REMAPPR_TBL_UPDATE, ver);
		for (size_t i = 0; i < n; i++) {
			bb_put8(&b, t[i]);
		}
		bb_table_end(&b);
	}
	bb_finalize(&b, 1, 1, 1);
	return remappr_config_decode_update(b.buf, b.len, out);
}

#define SET_ALL                                                                            \
	(REMAPPR_UPDATE_SET_CONFIRM_S | REMAPPR_UPDATE_SET_CHECKS | REMAPPR_UPDATE_SET_ROUTE)

ZTEST(update_decode, test_absent_sets_nothing)
{
	struct remappr_update_settings out = {.set = 0xFF};

	zassert_equal(decode_raw(1, NULL, 0, &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, 0);
}

ZTEST(update_decode, test_all_fields)
{
	const uint8_t t[] = {SET_ALL, 0x2C, 0x01, REMAPPR_UPDATE_CHECK_APP, 2, 0xAA};
	struct remappr_update_settings out;

	zassert_equal(decode_raw(1, t, sizeof(t), &out), REMAPPR_CONFIG_OK,
		      "a trailing byte from a later version is skipped");
	zassert_equal(out.set, SET_ALL);
	zassert_equal(out.confirm_s, 300);
	zassert_equal(out.checks, REMAPPR_UPDATE_CHECK_APP);
	zassert_equal(out.route, 2);
}

ZTEST(update_decode, test_clear_fields_not_checked)
{
	const uint8_t t[] = {REMAPPR_UPDATE_SET_ROUTE, 0xFF, 0xFF, 0xFF, 0};
	struct remappr_update_settings out;

	zassert_equal(decode_raw(1, t, sizeof(t), &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.set, REMAPPR_UPDATE_SET_ROUTE);
	zassert_equal(out.route, 0);
}

ZTEST(update_decode, test_bounds)
{
	struct remappr_update_settings out;
	const uint8_t low[] = {REMAPPR_UPDATE_SET_CONFIRM_S, 4, 0, 0, 0};
	const uint8_t high[] = {REMAPPR_UPDATE_SET_CONFIRM_S, 0x59, 0x02, 0, 0}; /* 601 */
	const uint8_t edge[] = {REMAPPR_UPDATE_SET_CONFIRM_S, 0x58, 0x02, 0, 0}; /* 600 */
	const uint8_t checks[] = {REMAPPR_UPDATE_SET_CHECKS, 0, 0, 0x04, 0};

	zassert_equal(decode_raw(1, low, sizeof(low), &out), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(out.set, 0, "a refused table leaves nothing set");
	zassert_equal(decode_raw(1, high, sizeof(high), &out), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(decode_raw(1, edge, sizeof(edge), &out), REMAPPR_CONFIG_OK);
	zassert_equal(out.confirm_s, 600);
	zassert_equal(decode_raw(1, checks, sizeof(checks), &out), REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(update_decode, test_frame_and_version)
{
	const uint8_t t[] = {0, 0, 0, 0, 0};
	struct remappr_update_settings out;

	zassert_equal(decode_raw(1, t, 4, &out), REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_equal(decode_raw(2, t, sizeof(t), &out), REMAPPR_CONFIG_ERR_TABLE_VER);
}

ZTEST_SUITE(update_decode, NULL, NULL, NULL, NULL, NULL);
