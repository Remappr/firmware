/*
 * Diagnostics wire-codec unit tests (§20, Phase H): round-trip, exact wire
 * layout, flag packing, bounds/truncation/version guards, and the
 * out-always-written contract. Pure native_sim, mirroring the lib/safe_mode and
 * lib/config_blob codec test idiom.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/diagnostics.h>
#include <zephyr/ztest.h>
#include <string.h>

/* ---- helpers --------------------------------------------------------- */

static struct remappr_diagnostics sample(void)
{
	struct remappr_diagnostics d = {
		.role              = 1,   /* DONGLE-ish raw value */
		.personality       = 3,   /* RECOVERY raw value   */
		.safe_mode         = true,
		.config_present    = true,
		.config_valid      = false,
		.role_fallback     = true,
		.budget_ok         = true,
		.budget_valid      = true,
		.reset_cause_valid = true,
		.stack_valid       = true,
		.boot_attempts     = 0x1234,
		.reset_cause       = 0xDEADBEEF,
		.config_version    = 0x01020304,
		.module_count      = 5,
		.enabled_modules   = 0xCAFEF00D,
		.stack_min_free    = 0xABCD,
	};

	for (size_t i = 0; i < REMAPPR_DIAG_POOL_COUNT; i++) {
		d.pools[i].used     = (uint16_t)(0x100 + i);
		d.pools[i].capacity = (uint16_t)(0x200 + i);
	}
	return d;
}

static void assert_eq(const struct remappr_diagnostics *a,
		      const struct remappr_diagnostics *b)
{
	zassert_equal(a->role, b->role);
	zassert_equal(a->personality, b->personality);
	zassert_equal(a->safe_mode, b->safe_mode);
	zassert_equal(a->config_present, b->config_present);
	zassert_equal(a->config_valid, b->config_valid);
	zassert_equal(a->role_fallback, b->role_fallback);
	zassert_equal(a->budget_ok, b->budget_ok);
	zassert_equal(a->budget_valid, b->budget_valid);
	zassert_equal(a->reset_cause_valid, b->reset_cause_valid);
	zassert_equal(a->stack_valid, b->stack_valid);
	zassert_equal(a->boot_attempts, b->boot_attempts);
	zassert_equal(a->reset_cause, b->reset_cause);
	zassert_equal(a->config_version, b->config_version);
	zassert_equal(a->module_count, b->module_count);
	zassert_equal(a->enabled_modules, b->enabled_modules);
	zassert_equal(a->stack_min_free, b->stack_min_free);
	for (size_t i = 0; i < REMAPPR_DIAG_POOL_COUNT; i++) {
		zassert_equal(a->pools[i].used, b->pools[i].used);
		zassert_equal(a->pools[i].capacity, b->pools[i].capacity);
	}
}

/* ---- round-trip ------------------------------------------------------ */

ZTEST(diagnostics, test_round_trip_full)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];
	size_t n = 0;

	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), &n),
		      REMAPPR_DIAG_OK);
	zassert_equal(n, REMAPPR_DIAG_WIRE_LEN);

	struct remappr_diagnostics out;

	zassert_equal(remappr_diagnostics_decode(buf, n, &out), REMAPPR_DIAG_OK);
	assert_eq(&in, &out);
}

ZTEST(diagnostics, test_round_trip_zeroed)
{
	struct remappr_diagnostics in = {0};
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];
	size_t n = 0;

	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), &n),
		      REMAPPR_DIAG_OK);
	zassert_equal(buf[3], 0); /* no flags set */

	struct remappr_diagnostics out;

	zassert_equal(remappr_diagnostics_decode(buf, n, &out), REMAPPR_DIAG_OK);
	assert_eq(&in, &out);
}

/* ---- exact wire layout (pin the contract) ---------------------------- */

ZTEST(diagnostics, test_wire_layout)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];
	size_t n = 0;

	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), &n),
		      REMAPPR_DIAG_OK);

	zassert_equal(buf[0], REMAPPR_DIAG_FRAME_VERSION);
	zassert_equal(buf[1], 1);   /* role */
	zassert_equal(buf[2], 3);   /* personality */
	/* boot_attempts LE @4 */
	zassert_equal(buf[4], 0x34);
	zassert_equal(buf[5], 0x12);
	/* reset_cause LE @6 */
	zassert_equal(buf[6], 0xEF);
	zassert_equal(buf[7], 0xBE);
	zassert_equal(buf[8], 0xAD);
	zassert_equal(buf[9], 0xDE);
	/* config_version LE @10 */
	zassert_equal(buf[10], 0x04);
	zassert_equal(buf[13], 0x01);
	zassert_equal(buf[14], 5);  /* module_count */
	/* enabled_modules LE @15 */
	zassert_equal(buf[15], 0x0D);
	zassert_equal(buf[18], 0xCA);
	/* stack_min_free LE @19 */
	zassert_equal(buf[19], 0xCD);
	zassert_equal(buf[20], 0xAB);
	/* first pool used/capacity LE @21 */
	zassert_equal(buf[21], 0x00);
	zassert_equal(buf[22], 0x01);
	zassert_equal(buf[23], 0x00);
	zassert_equal(buf[24], 0x02);
}

ZTEST(diagnostics, test_flag_bits)
{
	struct remappr_diagnostics in = {0};
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];

	in.safe_mode = true;
	in.stack_valid = true;
	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), NULL),
		      REMAPPR_DIAG_OK);
	zassert_equal(buf[3],
		      REMAPPR_DIAG_FLAG_SAFE_MODE | REMAPPR_DIAG_FLAG_STACK_VALID);

	struct remappr_diagnostics out;

	zassert_equal(remappr_diagnostics_decode(buf, sizeof(buf), &out),
		      REMAPPR_DIAG_OK);
	zassert_true(out.safe_mode);
	zassert_true(out.stack_valid);
	zassert_false(out.config_present);
	zassert_false(out.budget_ok);
}

/* ---- encode bounds --------------------------------------------------- */

ZTEST(diagnostics, test_encode_cap_too_small)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];
	size_t n = 123;

	zassert_equal(remappr_diagnostics_encode(&in, buf,
						 REMAPPR_DIAG_WIRE_LEN - 1, &n),
		      REMAPPR_DIAG_ERR_BOUNDS);
	zassert_equal(n, 0); /* out_len always set, 0 on error */
}

ZTEST(diagnostics, test_encode_null_args)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];
	size_t n = 7;

	zassert_equal(remappr_diagnostics_encode(NULL, buf, sizeof(buf), &n),
		      REMAPPR_DIAG_ERR_BOUNDS);
	zassert_equal(n, 0);
	zassert_equal(remappr_diagnostics_encode(&in, NULL, sizeof(buf), &n),
		      REMAPPR_DIAG_ERR_BOUNDS);
	zassert_equal(n, 0);
}

ZTEST(diagnostics, test_encode_exact_and_oversized_cap)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN + 8];
	size_t n = 0;

	memset(buf, 0x55, sizeof(buf));
	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), &n),
		      REMAPPR_DIAG_OK);
	zassert_equal(n, REMAPPR_DIAG_WIRE_LEN);
	/* trailing bytes past the frame are left untouched */
	zassert_equal(buf[REMAPPR_DIAG_WIRE_LEN], 0x55);
}

/* ---- decode truncation / version ------------------------------------- */

ZTEST(diagnostics, test_decode_truncated)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];

	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), NULL),
		      REMAPPR_DIAG_OK);

	struct remappr_diagnostics out;

	memset(&out, 0xAA, sizeof(out));
	zassert_equal(remappr_diagnostics_decode(buf, REMAPPR_DIAG_WIRE_LEN - 1,
						 &out),
		      REMAPPR_DIAG_ERR_TRUNCATED);
	/* out fully zeroed even on error */
	struct remappr_diagnostics zero = {0};

	assert_eq(&out, &zero);
}

ZTEST(diagnostics, test_decode_empty_and_null)
{
	uint8_t buf[1] = {REMAPPR_DIAG_FRAME_VERSION};
	struct remappr_diagnostics out;

	zassert_equal(remappr_diagnostics_decode(NULL, 10, &out),
		      REMAPPR_DIAG_ERR_TRUNCATED);
	zassert_equal(remappr_diagnostics_decode(buf, 0, &out),
		      REMAPPR_DIAG_ERR_TRUNCATED);
	/* out==NULL must not crash */
	zassert_equal(remappr_diagnostics_decode(buf, 1, NULL),
		      REMAPPR_DIAG_ERR_TRUNCATED);
}

ZTEST(diagnostics, test_decode_bad_version)
{
	struct remappr_diagnostics in = sample();
	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];

	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), NULL),
		      REMAPPR_DIAG_OK);
	buf[0] = REMAPPR_DIAG_FRAME_VERSION + 1;

	struct remappr_diagnostics out;

	memset(&out, 0x77, sizeof(out));
	zassert_equal(remappr_diagnostics_decode(buf, sizeof(buf), &out),
		      REMAPPR_DIAG_ERR_VERSION);
	struct remappr_diagnostics zero = {0};

	assert_eq(&out, &zero);
}

/* ---- width / endianness extremes ------------------------------------- */

ZTEST(diagnostics, test_width_extremes)
{
	struct remappr_diagnostics in = {0};

	in.boot_attempts   = 0xFFFF;
	in.reset_cause     = 0xFFFFFFFF;
	in.config_version  = 0xFFFFFFFF;
	in.enabled_modules = 0xFFFFFFFF;
	in.stack_min_free  = 0xFFFF;
	in.module_count    = 0xFF;
	in.pools[REMAPPR_DIAG_POOL_LEADERS].used     = 0xFFFF;
	in.pools[REMAPPR_DIAG_POOL_LEADERS].capacity = 0xFFFF;

	uint8_t buf[REMAPPR_DIAG_WIRE_LEN];
	struct remappr_diagnostics out;

	zassert_equal(remappr_diagnostics_encode(&in, buf, sizeof(buf), NULL),
		      REMAPPR_DIAG_OK);
	zassert_equal(remappr_diagnostics_decode(buf, sizeof(buf), &out),
		      REMAPPR_DIAG_OK);
	assert_eq(&in, &out);
}

ZTEST_SUITE(diagnostics, NULL, NULL, NULL, NULL, NULL);
