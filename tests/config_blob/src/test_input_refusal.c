/*
 * A blob that binds an encoder or a slider the image does not have is refused
 * (memory sweep 2026-11 #7). The keyboard sizes its encoder and slider binding
 * pools from its devicetree, so an image with none has empty pools, and one
 * built without the decoders (CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS / _SLIDERS =
 * n, tests/config_blob_no_inputs) refuses through remappr_config_encoders_check
 * and remappr_config_sliders_check with a count of 0. Its store gate runs the
 * same checks with the encoders it can bind.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the encoder/slider refusal, no abstraction

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04

static struct remappr_behavior g_behaviors[2];
static struct remappr_behavior g_cells[2];

/* An image with no encoder and no slider: no binding pools at all. */
static const struct remappr_config_pools no_inputs = {
	.behaviors = g_behaviors,
	.behaviors_cap = 2,
	.cells = g_cells,
	.cells_cap = 2,
};

enum bind { BIND_NONE, BIND_ENCODER, BIND_SLIDER, BIND_EMPTY_TABLES };

static struct bb g_b;

/* 1 layer x 2 positions of KEY A, then what @p what binds, encoder or slider
 * index @p index. */
static const struct bb *build(enum bind what, uint8_t index)
{
	static const uint16_t binds[2] = {0, 0};
	const uint8_t slider[6] = {index, REMAPPR_SLIDER_ANY_LAYER, REMAPPR_SLIDER_KIND_LEVEL,
				   REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 255};

	bb_init(&g_b);
	bb_layer(&g_b, 1, 2, 200, 0);
	bb_behaviors_begin(&g_b, 1);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&g_b);
	bb_bindings(&g_b, binds, 2);
	if (what == BIND_ENCODER || what == BIND_EMPTY_TABLES) {
		bb_encoders_begin(&g_b, what == BIND_ENCODER ? 1U : 0U);
		if (what == BIND_ENCODER) {
			bb_encoder(&g_b, index, REMAPPR_ENCODER_ANY_LAYER, 0,
				   REMAPPR_ENCODER_BH_NONE, REMAPPR_ENCODER_BH_NONE);
		}
		bb_encoders_end(&g_b);
	}
	if (what == BIND_SLIDER || what == BIND_EMPTY_TABLES) {
		bb_sliders_begin(&g_b, what == BIND_SLIDER ? 1U : 0U);
		if (what == BIND_SLIDER) {
			bb_slider(&g_b, slider, REMAPPR_SLIDER_BH_NONE, REMAPPR_SLIDER_BH_NONE);
		}
		bb_sliders_end(&g_b);
	}
	bb_finalize(&g_b, 2, 1, 1);
	return &g_b;
}

static int decode(enum bind what)
{
	const struct bb *b = build(what, 0);
	struct remappr_keymap km;

	return remappr_config_decode_keymap(b->buf, b->len, &no_inputs, &km);
}

ZTEST(blob_input_refusal, test_decode_refuses_a_missing_encoder)
{
	const int rc = decode(BIND_ENCODER);

	zassert_not_equal(rc, REMAPPR_CONFIG_OK, "an encoder binding with no encoder decodes");
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
	zassert_equal(rc, REMAPPR_CONFIG_ERR_BOUNDS, "no room in an empty pool");
#else
	zassert_equal(rc, REMAPPR_CONFIG_ERR_REFERENCE, "no decoder: names no encoder");
#endif
}

ZTEST(blob_input_refusal, test_decode_refuses_a_missing_slider)
{
	const int rc = decode(BIND_SLIDER);

	zassert_not_equal(rc, REMAPPR_CONFIG_OK, "a slider binding with no slider decodes");
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
	zassert_equal(rc, REMAPPR_CONFIG_ERR_BOUNDS, "no room in an empty pool");
#else
	zassert_equal(rc, REMAPPR_CONFIG_ERR_REFERENCE, "no decoder: names no slider");
#endif
}

ZTEST(blob_input_refusal, test_decode_takes_a_blob_binding_neither)
{
	struct remappr_keymap km;
	const struct bb *b = build(BIND_NONE, 0);

	zassert_equal(remappr_config_decode_keymap(b->buf, b->len, &no_inputs, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_encoders, 0);
	zassert_equal(km.num_sliders, 0);

	/* Empty tables bind nothing either. */
	b = build(BIND_EMPTY_TABLES, 0);
	zassert_equal(remappr_config_decode_keymap(b->buf, b->len, &no_inputs, &km),
		      REMAPPR_CONFIG_OK);
}

ZTEST(blob_input_refusal, test_encoders_check_by_index)
{
	const struct bb *b = build(BIND_ENCODER, 1);

	zassert_equal(remappr_config_encoders_check(b->buf, b->len, 2), REMAPPR_CONFIG_OK);
	zassert_equal(remappr_config_encoders_check(b->buf, b->len, 1),
		      REMAPPR_CONFIG_ERR_REFERENCE, "encoder 1 on a one-encoder image");
	zassert_equal(remappr_config_encoders_check(b->buf, b->len, 0),
		      REMAPPR_CONFIG_ERR_REFERENCE, "any encoder on an image with none");

	b = build(BIND_NONE, 0);
	zassert_equal(remappr_config_encoders_check(b->buf, b->len, 0), REMAPPR_CONFIG_OK,
		      "an absent table passes");
	b = build(BIND_EMPTY_TABLES, 0);
	zassert_equal(remappr_config_encoders_check(b->buf, b->len, 0), REMAPPR_CONFIG_OK,
		      "an empty table passes");
}

ZTEST(blob_input_refusal, test_encoders_check_refuses_a_short_table)
{
	/* Claims two entries, carries one. */
	bb_init(&g_b);
	bb_layer(&g_b, 1, 1, 200, 0);
	bb_behaviors_begin(&g_b, 1);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&g_b);
	bb_bindings(&g_b, (const uint16_t[]){0}, 1);
	bb_encoders_begin(&g_b, 2);
	bb_encoder(&g_b, 0, REMAPPR_ENCODER_ANY_LAYER, 0, REMAPPR_ENCODER_BH_NONE,
		   REMAPPR_ENCODER_BH_NONE);
	bb_encoders_end(&g_b);
	bb_finalize(&g_b, 2, 1, 1);

	zassert_equal(remappr_config_encoders_check(g_b.buf, g_b.len, 4),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(blob_input_refusal, test_sliders_check_refuses_any_slider_with_none)
{
	const struct bb *b = build(BIND_SLIDER, 0);

	zassert_equal(remappr_config_sliders_check(b->buf, b->len, 0),
		      REMAPPR_CONFIG_ERR_REFERENCE);
	zassert_equal(remappr_config_sliders_check(b->buf, b->len, 1), REMAPPR_CONFIG_OK);
}

ZTEST_SUITE(blob_input_refusal, NULL, NULL, NULL, NULL, NULL);
