/*
 * Macro-table decode suite (§43.5): the optional TBL_MACRO decodes into the
 * macros + shared macro_steps pools, a REMAPPR_BH_MACRO cell carries its macro
 * index in `tap`, and the final gate rejects a macro index that is out of range
 * (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_C    0x06
#define U_LCTL 0xE0

static struct remappr_behavior g_behaviors[8];
static struct remappr_behavior g_cells[8];
static struct remappr_combo g_combos[2];
static uint16_t g_combo_pos[8];
static struct remappr_macro g_macros[4];
static struct remappr_macro_step g_macro_steps[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 8,
	.cells = g_cells,
	.cells_cap = 8,
	.combos = g_combos,
	.combos_cap = 2,
	.combo_positions = g_combo_pos,
	.combo_positions_cap = 8,
	.macros = g_macros,
	.macros_cap = 4,
	.macro_steps = g_macro_steps,
	.macro_steps_cap = 16,
};

/*
 * 1 layer × 1 position. Behavior 0 = MACRO ref 0. Macro 0 = Ctrl+C:
 * PRESS LCTRL, TAP C, RELEASE LCTRL.
 */
static void build_ctrl_c(struct bb *b)
{
	static const uint16_t binds[1] = {0};

	bb_init(b);
	bb_layer(b, 1, 1, 200, 0);

	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_MACRO, 0, 0, /*tap=macro idx*/ 0, 0, 0, 0, 0);
	bb_behaviors_end(b);

	bb_macros_begin(b, 1);
	bb_macro_begin(b, 3);
	bb_macro_step(b, REMAPPR_MACRO_PRESS, U_LCTL);
	bb_macro_step(b, REMAPPR_MACRO_TAP, U_C);
	bb_macro_step(b, REMAPPR_MACRO_RELEASE, U_LCTL);
	bb_macros_end(b);

	bb_bindings(b, binds, 1);
	bb_finalize(b, 1, REMAPPR_BLOB_READER_VERSION, 1);
}

ZTEST(blob_macro, test_decodes_macro_table)
{
	struct bb b;
	struct remappr_keymap km;

	build_ctrl_c(&b);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_macros, 1);
	zassert_not_null(km.macros);
	zassert_equal(km.macros[0].num_steps, 3);
	zassert_equal(km.macros[0].flags, 0, "a v1 macro decodes with no flags");

	const struct remappr_macro_step *s = km.macros[0].steps;

	zassert_equal(s[0].op, REMAPPR_MACRO_PRESS);
	zassert_equal(s[0].arg, U_LCTL);
	zassert_equal(s[1].op, REMAPPR_MACRO_TAP);
	zassert_equal(s[1].arg, U_C);
	zassert_equal(s[2].op, REMAPPR_MACRO_RELEASE);
	zassert_equal(s[2].arg, U_LCTL);

	/* The cell is a MACRO behavior whose `tap` indexes macro 0. */
	const struct remappr_behavior *cell = remappr_keymap_cell(&km, 0, 0);

	zassert_equal(cell->type, REMAPPR_BH_MACRO);
	zassert_equal(cell->tap, 0);
}

/* A BH_MACRO referencing a non-existent macro must be rejected (§21). */
ZTEST(blob_macro, test_rejects_out_of_range_macro_ref)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_MACRO, 0, 0, /*tap=*/ 5, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_macros_begin(&b, 1);
	bb_macro_begin(&b, 1);
	bb_macro_step(&b, REMAPPR_MACRO_TAP, U_C);
	bb_macros_end(&b);
	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 1, REMAPPR_BLOB_READER_VERSION, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

/* No TBL_MACRO at all → num_macros 0, decode still OK (optional table). */
ZTEST(blob_macro, test_absent_macro_table_is_ok)
{
	struct bb b;
	struct remappr_keymap km;
	static const uint16_t binds[1] = {0};

	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, U_C, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, binds, 1);
	bb_finalize(&b, 1, REMAPPR_BLOB_READER_VERSION, 1);

	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_macros, 0);
	zassert_is_null(km.macros);
}

/* ---- §17 macro secrets: v2 flags + read-back redaction --------------- */

/*
 * 1 behavior / 2 macros (TBL_MACRO v2): macro 0 PUBLIC (2 steps), macro 1
 * PRIVATE (3 steps — a stand-in "password"). Records each macro's step-byte
 * span [*_off, *_end) in blob-absolute coordinates so redaction can be checked
 * to the byte.
 */
static void build_two_macros_v2(struct bb *b, uint32_t *pub_off, uint32_t *pub_end,
				uint32_t *priv_off, uint32_t *priv_end)
{
	static const uint16_t binds[1] = {0};

	bb_init(b);
	bb_layer(b, 1, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_MACRO, 0, 0, /*tap=macro idx*/ 0, 0, 0, 0, 0);
	bb_behaviors_end(b);

	bb_macros_begin_v2(b, 2);
	bb_macro_begin_v2(b, 2, 0); /* macro 0: public */
	*pub_off = b->len;
	bb_macro_step(b, REMAPPR_MACRO_TAP, U_C);
	bb_macro_step(b, REMAPPR_MACRO_TAP, U_C);
	*pub_end = b->len;
	bb_macro_begin_v2(b, 3, REMAPPR_MACRO_FLAG_PRIVATE); /* macro 1: secret */
	*priv_off = b->len;
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x04); /* 'a' */
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x05); /* 'b' */
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x06); /* 'c' */
	*priv_end = b->len;
	bb_macros_end(b);

	bb_bindings(b, binds, 1);
	bb_finalize(b, 1, REMAPPR_BLOB_READER_VERSION, 1);
}

/* A v2 macro table decodes, carrying each macro's flags; steps still decode. */
ZTEST(blob_macro, test_decodes_macro_table_v2_flags)
{
	struct bb b;
	struct remappr_keymap km;
	uint32_t po, pe, vo, ve;

	build_two_macros_v2(&b, &po, &pe, &vo, &ve);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_macros, 2);
	zassert_equal(km.macros[0].flags, 0, "public macro has no flags");
	zassert_true(km.macros[1].flags & REMAPPR_MACRO_FLAG_PRIVATE,
		     "private macro keeps its flag through decode");
	zassert_equal(km.macros[0].num_steps, 2);
	zassert_equal(km.macros[1].num_steps, 3);
	zassert_equal(km.macros[1].steps[0].arg, 0x04, "private steps still decode");
}

/* The redaction blanks exactly the private macro's step bytes and nothing else. */
ZTEST(blob_macro, test_redacts_private_macro_steps)
{
	struct bb b;
	uint8_t orig[BB_CAP];
	uint32_t po, pe, vo, ve;
	bool had_secret = false;

	build_two_macros_v2(&b, &po, &pe, &vo, &ve);
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL), REMAPPR_CONFIG_OK);

	memcpy(orig, b.buf, b.len);
	for (uint32_t i = vo; i < ve; i++) {
		if (orig[i] != 0) {
			had_secret = true; /* guard against a vacuous pass */
		}
	}
	zassert_true(had_secret, "test blob must carry a non-zero secret");

	/* Redact the whole blob in place (off = 0, n = len). */
	remappr_config_redact_private_macros(b.buf, b.len, 0, b.buf, b.len);

	for (uint32_t i = vo; i < ve; i++) {
		zassert_equal(b.buf[i], 0, "private step byte %u leaked", i);
	}
	for (uint32_t i = 0; i < b.len; i++) {
		if (i >= vo && i < ve) {
			continue; /* the only bytes allowed to change */
		}
		zassert_equal(b.buf[i], orig[i],
			      "non-secret byte %u changed (structure/public step)", i);
	}
}

/* Redaction is offset-correct across arbitrary chunk windows (the host reads the
 * blob back in 64-byte frames, so a secret can straddle a chunk boundary). */
ZTEST(blob_macro, test_redacts_across_chunk_boundary)
{
	struct bb b;
	uint32_t po, pe, vo, ve;

	build_two_macros_v2(&b, &po, &pe, &vo, &ve);

	/* (a) A window over only the MIDDLE private step: those 4 bytes come back zeroed. */
	{
		uint32_t woff = vo + 4U; /* skip the 1st private step */
		uint16_t wn = 4U;        /* exactly the 2nd step */
		uint8_t chunk[16];

		memcpy(chunk, &b.buf[woff], wn);
		remappr_config_redact_private_macros(b.buf, b.len, woff, chunk, wn);
		for (uint16_t i = 0; i < wn; i++) {
			zassert_equal(chunk[i], 0, "mid-private byte %u leaked", i);
		}
	}

	/* (b) A window wholly inside the PUBLIC macro passes through verbatim. */
	{
		uint16_t wn = (uint16_t)(pe - po);
		uint8_t chunk[16];

		memcpy(chunk, &b.buf[po], wn);
		remappr_config_redact_private_macros(b.buf, b.len, po, chunk, wn);
		zassert_mem_equal(chunk, &b.buf[po], wn,
				  "public window must pass through unredacted");
	}

	/* (c) A window straddling the public/private boundary: public half + the
	 * private macro's HEADER kept, only the private STEP bytes zeroed. */
	{
		uint32_t woff = pe - 4U;                     /* last public step ... */
		uint16_t wn = (uint16_t)((vo + 4U) - woff);  /* ... through 1st private step */
		uint8_t chunk[32];
		uint8_t expect[32];

		memcpy(chunk, &b.buf[woff], wn);
		memcpy(expect, &b.buf[woff], wn);
		for (uint16_t i = 0; i < wn; i++) {
			if (woff + i >= vo) {
				expect[i] = 0; /* only the private step bytes vanish */
			}
		}
		remappr_config_redact_private_macros(b.buf, b.len, woff, chunk, wn);
		zassert_mem_equal(chunk, expect, wn,
				  "straddling window: public + header kept, secret zeroed");
	}
}

/* Regression: a second (shadow) TBL_MACRO v2 table — duplicate ids are admitted
 * by the validator, the decoder uses only the first — must be scrubbed too. */
ZTEST(blob_macro, test_redacts_private_steps_in_every_macro_table)
{
	struct bb b;
	uint32_t s1_off = 0U, s1_end = 0U, s2_off = 0U, s2_end = 0U;

	bb_init(&b);
	for (int t = 0; t < 2; t++) {
		bb_macros_begin_v2(&b, 1);
		bb_macro_begin_v2(&b, 2, REMAPPR_MACRO_FLAG_PRIVATE);
		if (t == 0) {
			s1_off = b.len;
		} else {
			s2_off = b.len;
		}
		bb_macro_step(&b, REMAPPR_MACRO_TAP, 0x04);
		bb_macro_step(&b, REMAPPR_MACRO_TAP, 0x05);
		if (t == 0) {
			s1_end = b.len;
		} else {
			s2_end = b.len;
		}
		bb_macros_end(&b);
	}
	bb_finalize(&b, 1, REMAPPR_BLOB_READER_VERSION, 1);
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL), REMAPPR_CONFIG_OK);

	remappr_config_redact_private_macros(b.buf, b.len, 0, b.buf, b.len);

	for (uint32_t i = s1_off; i < s1_end; i++) {
		zassert_equal(b.buf[i], 0, "first table step byte %u leaked", i);
	}
	for (uint32_t i = s2_off; i < s2_end; i++) {
		zassert_equal(b.buf[i], 0, "shadow table step byte %u leaked", i);
	}
}

/* A legacy v1 macro table has no flags field, so nothing is ever redacted (the
 * read-back is byte-identical to the stored blob). */
ZTEST(blob_macro, test_v1_macro_never_redacted)
{
	struct bb b;
	uint8_t orig[BB_CAP];

	build_ctrl_c(&b); /* v1 macro table */
	zassert_equal(remappr_blob_validate(b.buf, b.len, NULL), REMAPPR_CONFIG_OK);

	memcpy(orig, b.buf, b.len);
	remappr_config_redact_private_macros(b.buf, b.len, 0, b.buf, b.len);
	zassert_mem_equal(b.buf, orig, b.len, "v1 blob must be returned untouched");
}

ZTEST_SUITE(blob_macro, NULL, NULL, NULL, NULL, NULL);
