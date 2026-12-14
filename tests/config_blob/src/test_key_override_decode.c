/*
 * Key-override decode suite (§43.5): the TBL_KEY_OVERRIDE table decodes into the
 * keymap's key_overrides[] pool, the table is optional, and the final gate
 * rejects a layer mask that names a layer outside the keymap's layer count
 * (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A 0x04
#define U_B 0x05

static struct remappr_behavior g_behaviors[4];
static struct remappr_behavior g_cells[8];
static struct remappr_key_override g_overrides[4];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 4,
	.cells = g_cells,
	.cells_cap = 8,
	.key_overrides = g_overrides,
	.key_overrides_cap = 4,
};

/* 2 layers x 1 position bound to behavior 0 (KEY A), plus one optional
 * key-override table that the caller fills via @p ovr. */
static void build(struct bb *b, void (*ovr)(struct bb *))
{
	static const uint16_t binds[2] = {0, 0};

	bb_init(b);
	bb_layer(b, 2, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 2);
	if (ovr != NULL) {
		ovr(b);
	}
	bb_finalize(b, 2, 1, 1);
}

static void ovr_shift_a_to_b(struct bb *b)
{
	bb_key_overrides_begin(b, 1);
	/* shift+A => ctrl+B, suppress shift, enabled on layer 1 only. */
	bb_key_override(b, U_A, REMAPPR_MOD_LSHIFT, REMAPPR_MOD_LCTRL,
			REMAPPR_MOD_LSHIFT, U_B, REMAPPR_MOD_LCTRL,
			(uint16_t)(1U << 1));
	bb_key_overrides_end(b);
}

ZTEST(blob_key_override, test_decode_key_override)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, ovr_shift_a_to_b);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_key_overrides, 1);
	zassert_not_null(km.key_overrides);
	zassert_equal(km.key_overrides[0].trigger, U_A);
	zassert_equal(km.key_overrides[0].trigger_mods, REMAPPR_MOD_LSHIFT);
	zassert_equal(km.key_overrides[0].negative_mods, REMAPPR_MOD_LCTRL);
	zassert_equal(km.key_overrides[0].suppressed_mods, REMAPPR_MOD_LSHIFT);
	zassert_equal(km.key_overrides[0].replacement, U_B);
	zassert_equal(km.key_overrides[0].replacement_mods, REMAPPR_MOD_LCTRL);
	zassert_equal(km.key_overrides[0].layers, (uint16_t)(1U << 1));
}

ZTEST(blob_key_override, test_key_override_table_optional)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_key_overrides, 0);
	zassert_is_null(km.key_overrides);
}

static void ovr_layer_out_of_range(struct bb *b)
{
	bb_key_overrides_begin(b, 1);
	/* layer mask names layer 2, but the keymap only has layers 0..1. */
	bb_key_override(b, U_A, REMAPPR_MOD_LSHIFT, 0, 0, U_B, 0,
			(uint16_t)(1U << 2));
	bb_key_overrides_end(b);
}

ZTEST(blob_key_override, test_layer_mask_out_of_range)
{
	struct bb b;
	struct remappr_keymap km;

	build(&b, ovr_layer_out_of_range);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST_SUITE(blob_key_override, NULL, NULL, NULL, NULL, NULL);
