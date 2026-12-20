/*
 * Per-key RGB decode suite (§7 per-key RGB, M12.5): TBL_RGB expands into a
 * remappr_rgb_keymap, the per_layer flag is honored, an absent/disabled table
 * leaves per-key RGB off, and the final gate rejects oversized maps (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

ZTEST_SUITE(rgb_decode, NULL, NULL, NULL, NULL, NULL);

static struct remappr_rgb rgb_pool[64];

/* 2 layers x 2 positions, per-layer: L0 = red,green ; L1 = blue,white. */
static const uint8_t per_layer_cells[2 * 2 * 3] = {
	255, 0, 0,   0, 255, 0,
	0, 0, 255,   255, 255, 255,
};

ZTEST(rgb_decode, test_decode_per_layer)
{
	struct bb b;
	struct remappr_rgb_keymap map;

	bb_init(&b);
	bb_rgb(&b, 2, 2, true, per_layer_cells);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_rgb(b.buf, b.len, rgb_pool,
						ARRAY_SIZE(rgb_pool), &map),
		      REMAPPR_CONFIG_OK);
	zassert_not_null(map.colors);
	zassert_equal(map.num_layers, 2);
	zassert_equal(map.num_positions, 2);
	zassert_true(map.per_layer);

	/* Spot-check the decoded cells directly (row-major [layer][pos]). */
	zassert_equal(map.colors[0].r, 255); /* L0P0 red */
	zassert_equal(map.colors[0].g, 0);
	zassert_equal(map.colors[3].r, 255); /* L1P1 white */
	zassert_equal(map.colors[3].g, 255);
	zassert_equal(map.colors[3].b, 255);
}

ZTEST(rgb_decode, test_decode_flat_map)
{
	struct bb b;
	struct remappr_rgb_keymap map;
	static const uint8_t flat_cells[2 * 3] = {10, 20, 30, 40, 50, 60};

	bb_init(&b);
	bb_rgb(&b, 1, 2, false, flat_cells);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_rgb(b.buf, b.len, rgb_pool,
						ARRAY_SIZE(rgb_pool), &map),
		      REMAPPR_CONFIG_OK);
	zassert_false(map.per_layer);
	zassert_equal(map.num_layers, 1);
	zassert_equal(map.colors[1].r, 40); /* second cell */
	zassert_equal(map.colors[1].g, 50);
	zassert_equal(map.colors[1].b, 60);
}

ZTEST(rgb_decode, test_absent_table_disables)
{
	struct bb b;
	struct remappr_rgb_keymap map;

	/* A blob with a LAYER table but no RGB table. */
	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_rgb(b.buf, b.len, rgb_pool,
						ARRAY_SIZE(rgb_pool), &map),
		      REMAPPR_CONFIG_OK);
	zassert_is_null(map.colors, "per-key RGB off when no table");
}

ZTEST(rgb_decode, test_disabled_mode_leaves_off)
{
	struct bb b;
	struct remappr_rgb_keymap map;

	/* Hand-build a TBL_RGB with mode = DISABLED. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_RGB, 1);
	bb_put8(&b, REMAPPR_RGB_MODE_DISABLED);
	bb_put8(&b, 0);          /* flags */
	bb_put8(&b, 0);          /* num_layers */
	bb_put8(&b, 0);          /* pad */
	bb_put16(&b, 0);         /* num_positions */
	bb_put16(&b, 0);         /* pad */
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_rgb(b.buf, b.len, rgb_pool,
						ARRAY_SIZE(rgb_pool), &map),
		      REMAPPR_CONFIG_OK);
	zassert_is_null(map.colors, "disabled mode leaves map empty");
}

ZTEST(rgb_decode, test_map_exceeds_pool)
{
	struct bb b;
	struct remappr_rgb_keymap map;
	static uint8_t big[4 * 3] = {0};

	bb_init(&b);
	bb_rgb(&b, 1, 4, false, big); /* 4 cells */
	bb_finalize(&b, 2, 1, 1);

	/* Pool of only 3 cells can't hold a 4-cell map. */
	zassert_equal(remappr_config_decode_rgb(b.buf, b.len, rgb_pool, 3, &map),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

/* ---- TBL_LIGHTING: boot state per target (device JSON v2 F6) -------------- */

ZTEST(rgb_decode, test_lighting_defaults)
{
	struct bb b;
	struct remappr_lighting_default ld[4];
	uint8_t n = 0xFF;

	/* Absent: nothing to apply. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_ALT_REPEAT, 1); /* some other table */
	bb_put16(&b, 0);
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_lighting(b.buf, b.len, ld, 4, &n), REMAPPR_CONFIG_OK);
	zassert_equal(n, 0);

	/* Underglow breathing, backlight solid, then a newer firmware's target
	 * and a newer effect: both skipped, not refused. */
	static const uint8_t entries[][6] = {
		{REMAPPR_LIGHT_UNDERGLOW, REMAPPR_RGB_BREATHING, 10, 255, 128, 40},
		{REMAPPR_LIGHT_BACKLIGHT, REMAPPR_RGB_SOLID, 0, 0, 200, 0},
		{REMAPPR_LIGHT_TARGET_LAST + 1, REMAPPR_RGB_SOLID, 0, 0, 1, 0},
		{REMAPPR_LIGHT_UNDERGLOW, REMAPPR_RGB_EFFECT_COUNT, 0, 0, 1, 0},
	};
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_LIGHTING, 1);
	bb_put8(&b, ARRAY_SIZE(entries));
	for (size_t i = 0; i < ARRAY_SIZE(entries); i++) {
		for (size_t k = 0; k < 6; k++) {
			bb_put8(&b, entries[i][k]);
		}
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_lighting(b.buf, b.len, ld, 4, &n), REMAPPR_CONFIG_OK);
	zassert_equal(n, 2);
	zassert_equal(ld[0].target, REMAPPR_LIGHT_UNDERGLOW);
	zassert_equal(ld[0].effect, REMAPPR_RGB_BREATHING);
	zassert_equal(ld[0].val, 128);
	zassert_equal(ld[0].speed, 40);
	zassert_equal(ld[1].target, REMAPPR_LIGHT_BACKLIGHT);
	zassert_equal(ld[1].val, 200);

	/* A count past the payload is a frame error. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_LIGHTING, 1);
	bb_put8(&b, 2);
	for (int i = 0; i < 6; i++) {
		bb_put8(&b, 0);
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_lighting(b.buf, b.len, ld, 4, &n),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}
