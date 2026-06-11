/*
 * Robustness / fuzz suite (§35): the validator and decoder are the only
 * attacker-reachable config parsers, so they must never crash or read out of
 * bounds on malformed input. Deterministic pseudo-random generator (no
 * Math.random — native_sim builds must be reproducible).
 *
 * A libFuzzer harness can target remappr_blob_validate / decode directly; this
 * suite is the always-on CI smoke version of that.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04

static struct remappr_behavior g_behaviors[16];
static struct remappr_behavior g_cells[64];
static struct remappr_combo g_combos[8];
static uint16_t g_combo_pos[32];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = 16,
	.cells = g_cells, .cells_cap = 64,
	.combos = g_combos, .combos_cap = 8,
	.combo_positions = g_combo_pos, .combo_positions_cap = 32,
};

/* Deterministic LCG (Numerical Recipes constants). */
static uint32_t rng_state;

static uint32_t rng_next(void)
{
	rng_state = rng_state * 1664525U + 1013904223U;
	return rng_state;
}

static bool result_in_range(int rc)
{
	return rc <= REMAPPR_CONFIG_OK && rc >= REMAPPR_CONFIG_ERR_REFERENCE;
}

ZTEST(blob_fuzz, test_random_buffers_never_crash)
{
	static uint8_t buf[512];
	struct remappr_keymap km;
	struct remappr_blob_header h;

	rng_state = 0x12345678U;
	for (int iter = 0; iter < 20000; iter++) {
		uint32_t len = rng_next() % (sizeof(buf) + 1U);

		for (uint32_t i = 0; i < len; i++) {
			buf[i] = (uint8_t)(rng_next() >> 16);
		}

		int rc = remappr_blob_validate(buf, len, &h);

		zassert_true(result_in_range(rc), "validate rc=%d", rc);

		/* decode() re-validates internally, so it is safe on junk too. */
		int dc = remappr_config_decode_keymap(buf, len, &pools, &km);

		zassert_true(result_in_range(dc), "decode rc=%d", dc);
	}
}

/* Build a known-good blob, then flip each byte in turn: must stay safe and,
 * for almost every flip, fail validation (CRC or framing). */
ZTEST(blob_fuzz, test_bitflip_mutations)
{
	struct bb good;
	struct remappr_keymap km;
	static const uint16_t binds[3] = {1, 0, 0};

	bb_init(&good);
	bb_layer(&good, 1, 3, 200, 0);
	bb_behaviors_begin(&good, 2);
	bb_behavior(&good, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(&good, REMAPPR_BH_MOD_TAP, 0, 0, U_A, REMAPPR_MOD_LSHIFT,
		    200, 0, 0);
	bb_behaviors_end(&good);
	bb_bindings(&good, binds, 3);
	bb_finalize(&good, 2, 1, 1);

	zassert_equal(remappr_config_decode_keymap(good.buf, good.len, &pools,
						   &km),
		      REMAPPR_CONFIG_OK, "baseline decodes");

	int accepted_mutations = 0;

	for (uint32_t i = 0; i < good.len; i++) {
		for (int bit = 0; bit < 8; bit++) {
			struct bb m = good;

			m.buf[i] ^= (uint8_t)(1U << bit);

			int rc = remappr_blob_validate(m.buf, m.len, NULL);

			zassert_true(result_in_range(rc), "validate rc=%d", rc);
			if (rc == REMAPPR_CONFIG_OK) {
				accepted_mutations++;
				/* If still structurally valid, decode must
				 * also stay in-range (never crash). */
				int dc = remappr_config_decode_keymap(
					m.buf, m.len, &pools, &km);
				zassert_true(result_in_range(dc),
					     "decode rc=%d", dc);
			}
		}
	}
	/* CRC32 covers the whole body, so every body/CRC flip fails. Only the
	 * non-CRC'd, non-gated header fields (schema_version, config_version,
	 * and the low bit of min_reader_version) can still validate — a small,
	 * bounded set relative to the ~700 bits in the blob. */
	zassert_true(accepted_mutations < 80,
		     "too many mutations slipped past validation: %d",
		     accepted_mutations);
}

ZTEST_SUITE(blob_fuzz, NULL, NULL, NULL, NULL, NULL);
