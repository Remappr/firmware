/*
 * Per-key static RGB map (§7 per-key RGB, M12.5): lookup, per-layer indexing,
 * out-of-range safety, and master-brightness scaling.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/rgb.h>

ZTEST_SUITE(rgb_keymap, NULL, NULL, NULL, NULL, NULL);

/* 2 layers x 3 positions. Layer 0: R,G,B. Layer 1: white, half-gray, black. */
static const struct remappr_rgb cells[2 * 3] = {
	{255, 0, 0}, {0, 255, 0}, {0, 0, 255},
	{255, 255, 255}, {128, 128, 128}, {0, 0, 0},
};
static const struct remappr_rgb_keymap km = {
	.colors = cells, .num_layers = 2, .num_positions = 3, .per_layer = true,
};

/* Flat map: same 3 colors regardless of active layer. */
static const struct remappr_rgb_keymap flat = {
	.colors = cells, .num_layers = 1, .num_positions = 3, .per_layer = false,
};

static void eq_rgb(struct remappr_rgb got, uint8_t r, uint8_t g, uint8_t b,
		   const char *msg)
{
	zassert_equal(got.r, r, "%s r", msg);
	zassert_equal(got.g, g, "%s g", msg);
	zassert_equal(got.b, b, "%s b", msg);
}

ZTEST(rgb_keymap, test_color_lookup_per_layer)
{
	eq_rgb(remappr_rgb_keymap_color(&km, 0, 0), 255, 0, 0, "L0P0 red");
	eq_rgb(remappr_rgb_keymap_color(&km, 0, 2), 0, 0, 255, "L0P2 blue");
	eq_rgb(remappr_rgb_keymap_color(&km, 1, 0), 255, 255, 255, "L1P0 white");
	eq_rgb(remappr_rgb_keymap_color(&km, 1, 1), 128, 128, 128, "L1P1 gray");
}

ZTEST(rgb_keymap, test_out_of_range_is_dark)
{
	eq_rgb(remappr_rgb_keymap_color(&km, 2, 0), 0, 0, 0, "layer past count");
	eq_rgb(remappr_rgb_keymap_color(&km, 0, 3), 0, 0, 0, "pos past count");
	eq_rgb(remappr_rgb_keymap_color(NULL, 0, 0), 0, 0, 0, "null map");
}

ZTEST(rgb_keymap, test_render_full_brightness_is_authored)
{
	/* val=255 leaves the authored color untouched; index maps 1:1 to pos. */
	eq_rgb(remappr_rgb_keymap_render(&km, 0, 1, 255), 0, 255, 0, "L0 idx1 green");
	eq_rgb(remappr_rgb_keymap_render(&km, 1, 0, 255), 255, 255, 255, "L1 idx0");
}

ZTEST(rgb_keymap, test_render_brightness_scales)
{
	/* Half brightness halves every channel. */
	eq_rgb(remappr_rgb_keymap_render(&km, 1, 0, 128), 128, 128, 128, "half white");
	eq_rgb(remappr_rgb_keymap_render(&km, 0, 0, 0), 0, 0, 0, "zero = dark");
	eq_rgb(remappr_rgb_keymap_render(&km, 0, 2, 128), 0, 0, 128, "half blue");
}

ZTEST(rgb_keymap, test_render_out_of_range_is_dark)
{
	eq_rgb(remappr_rgb_keymap_render(&km, 0, 9, 255), 0, 0, 0, "idx past count");
}

ZTEST(rgb_keymap, test_flat_map_ignores_layer)
{
	/* per_layer=false: any active layer shows layer-0 colors. */
	eq_rgb(remappr_rgb_keymap_color(&flat, 0, 0), 255, 0, 0, "L0 red");
	eq_rgb(remappr_rgb_keymap_color(&flat, 5, 0), 255, 0, 0, "L5 still red");
	eq_rgb(remappr_rgb_keymap_color(&flat, 9, 2), 0, 0, 255, "L9 still blue");
}
