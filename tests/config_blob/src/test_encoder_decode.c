/*
 * Encoder-binding decode suite (§4a): the TBL_ENCODER table decodes into the
 * keymap's encoders[] pool (cw/ccw/press resolved by BEHAVIOR-table index like
 * combos/leaders), the table is optional, an unbound direction (wire 0xFFFF)
 * yields a REMAPPR_BH_NONE no-op, and the final gate rejects an out-of-range
 * output index (§21), an over-cap count, or a truncated record.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04
#define U_B 0x05

static struct remappr_behavior g_behaviors[4];
static struct remappr_behavior g_cells[8];
static struct remappr_encoder g_encoders[4];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 4,
	.cells = g_cells,
	.cells_cap = 8,
	.encoders = g_encoders,
	.encoders_cap = 4,
};

/* 2 layers x 1 position bound to behavior 0 (KEY A); behaviors 0/1 = KEY A/B are
 * the encoder-output candidates. The caller fills the optional encoder table. */
static void build(struct bb *b, void (*enc)(struct bb *))
{
	static const uint16_t binds[2] = {0, 0};

	bb_init(b);
	bb_layer(b, 2, 1, 200, 0);
	bb_behaviors_begin(b, 2);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 2);
	if (enc != NULL) {
		enc(b);
	}
	bb_finalize(b, 2, 1, 1);
}

/* encoder 0, any layer: cw -> beh0 (A), ccw -> beh1 (B), press unbound. */
static void enc_cw0_ccw1(struct bb *b)
{
	bb_encoders_begin(b, 1);
	bb_encoder(b, 0, REMAPPR_ENCODER_ANY_LAYER, 0, 1,
		   REMAPPR_ENCODER_BH_NONE);
	bb_encoders_end(b);
}

ZTEST(blob_encoder, test_decode_encoder)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, enc_cw0_ccw1);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_encoders, 1);
	zassert_not_null(km.encoders);
	zassert_equal(km.encoders[0].encoder_index, 0);
	zassert_equal(km.encoders[0].layer, REMAPPR_ENCODER_ANY_LAYER);
	zassert_equal(km.encoders[0].cw.type, REMAPPR_BH_KEY);
	zassert_equal(km.encoders[0].cw.tap, U_A);
	zassert_equal(km.encoders[0].ccw.type, REMAPPR_BH_KEY);
	zassert_equal(km.encoders[0].ccw.tap, U_B);
	/* Unbound press decodes to a NONE no-op, not a dangling reference. */
	zassert_equal(km.encoders[0].press.type, REMAPPR_BH_NONE);
}

ZTEST(blob_encoder, test_encoder_table_optional)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_encoders, 0);
	zassert_is_null(km.encoders);
}

/* cw index 5 >= num_behaviors 2 -> the final gate rejects the reference. */
static void enc_bad_ref(struct bb *b)
{
	bb_encoders_begin(b, 1);
	bb_encoder(b, 0, REMAPPR_ENCODER_ANY_LAYER, 5, 1,
		   REMAPPR_ENCODER_BH_NONE);
	bb_encoders_end(b);
}

ZTEST(blob_encoder, test_output_index_out_of_range)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, enc_bad_ref);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

/* count 5 > encoders_cap 4 -> ERR_BOUNDS before any record is read. */
static void enc_over_cap(struct bb *b)
{
	bb_encoders_begin(b, 5);
	for (uint8_t i = 0; i < 5; i++) {
		bb_encoder(b, i, REMAPPR_ENCODER_ANY_LAYER, 0, 1,
			   REMAPPR_ENCODER_BH_NONE);
	}
	bb_encoders_end(b);
}

ZTEST(blob_encoder, test_encoder_over_cap)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, enc_over_cap);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

/* Header claims 2 encoders but only one 8-byte record follows -> the per-record
 * frame check rejects the short table. */
static void enc_truncated(struct bb *b)
{
	bb_encoders_begin(b, 2);
	bb_encoder(b, 0, REMAPPR_ENCODER_ANY_LAYER, 0, 1,
		   REMAPPR_ENCODER_BH_NONE);
	bb_encoders_end(b);
}

ZTEST(blob_encoder, test_truncated_record)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, enc_truncated);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST_SUITE(blob_encoder, NULL, NULL, NULL, NULL, NULL);
