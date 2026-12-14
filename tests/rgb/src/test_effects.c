/*
 * RGB effect engine (§7, M10): HSV conversion, per-effect behavior and the
 * cluster-sync determinism guarantee.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/rgb.h>

ZTEST_SUITE(rgb_effects, NULL, NULL, NULL, NULL, NULL);

static bool rgb_eq(struct remappr_rgb a, struct remappr_rgb b)
{
	return a.r == b.r && a.g == b.g && a.b == b.b;
}

ZTEST(rgb_effects, test_hsv_primaries)
{
	struct remappr_rgb red = remappr_rgb_from_hsv(0, 255, 255);
	struct remappr_rgb black = remappr_rgb_from_hsv(100, 255, 0);
	struct remappr_rgb white = remappr_rgb_from_hsv(0, 0, 255);

	zassert_equal(red.r, 255);
	zassert_equal(red.g, 0);
	zassert_equal(red.b, 0);

	/* val 0 -> black at any hue/sat. */
	zassert_equal(black.r, 0);
	zassert_equal(black.g, 0);
	zassert_equal(black.b, 0);

	/* sat 0 -> white (all channels = val). */
	zassert_equal(white.r, 255);
	zassert_equal(white.g, 255);
	zassert_equal(white.b, 255);
}

ZTEST(rgb_effects, test_hsv_wheel_thirds)
{
	/* ~1/3 and ~2/3 around the wheel land on green-ish and blue-ish. */
	struct remappr_rgb green = remappr_rgb_from_hsv(85, 255, 255);
	struct remappr_rgb blue = remappr_rgb_from_hsv(170, 255, 255);

	zassert_true(green.g > green.r && green.g > green.b);
	zassert_true(blue.b > blue.r && blue.b > blue.g);
}

ZTEST(rgb_effects, test_cluster_sync_determinism)
{
	/* The whole point of §7: two nodes with the same RGB_SYNC and the same
	 * synced time render byte-identical pixels. */
	struct remappr_rgb_sync s = {
		.effect = REMAPPR_RGB_RAINBOW, .hue = 30, .sat = 255,
		.val = 200, .speed = 128, .epoch_ms = 1000,
	};

	for (uint16_t i = 0; i < 24; i++) {
		struct remappr_rgb node_a = remappr_rgb_render(&s, i, 24, 5000);
		struct remappr_rgb node_b = remappr_rgb_render(&s, i, 24, 5000);

		zassert_true(rgb_eq(node_a, node_b));
	}
}

ZTEST(rgb_effects, test_off_and_bounds)
{
	struct remappr_rgb_sync s = {.effect = REMAPPR_RGB_SOLID, .hue = 0,
				     .sat = 255, .val = 255};
	struct remappr_rgb off = remappr_rgb_render(
		&(struct remappr_rgb_sync){.effect = REMAPPR_RGB_OFF}, 0, 10, 0);

	zassert_equal(off.r, 0);
	zassert_equal(off.g, 0);
	zassert_equal(off.b, 0);

	/* index >= count and count == 0 are dark, never an out-of-range read. */
	struct remappr_rgb oob = remappr_rgb_render(&s, 10, 10, 0);
	struct remappr_rgb empty = remappr_rgb_render(&s, 0, 0, 0);

	zassert_equal(oob.r, 0);
	zassert_equal(empty.r, 0);

	/* NULL state is dark, not a crash. */
	struct remappr_rgb null_s = remappr_rgb_render(NULL, 0, 10, 0);

	zassert_equal(null_s.r, 0);
}

ZTEST(rgb_effects, test_solid_uniform_across_strip)
{
	struct remappr_rgb_sync s = {.effect = REMAPPR_RGB_SOLID, .hue = 90,
				     .sat = 200, .val = 150};
	struct remappr_rgb first = remappr_rgb_render(&s, 0, 16, 12345);

	for (uint16_t i = 1; i < 16; i++) {
		zassert_true(rgb_eq(first, remappr_rgb_render(&s, i, 16, 12345)));
	}
}

ZTEST(rgb_effects, test_breathing_pulses)
{
	struct remappr_rgb_sync s = {.effect = REMAPPR_RGB_BREATHING, .hue = 0,
				     .sat = 255, .val = 255, .speed = 64,
				     .epoch_ms = 0};
	/* Brightness must vary over time (not a constant). Sample the channel
	 * sum across a sweep and require both a low and a high. */
	int lo = 1000, hi = -1;

	for (uint32_t t = 0; t < 4000; t += 13) {
		struct remappr_rgb c = remappr_rgb_render(&s, 0, 1, t);
		int sum = c.r + c.g + c.b;

		if (sum < lo) {
			lo = sum;
		}
		if (sum > hi) {
			hi = sum;
		}
	}
	zassert_true(lo < 60, "breathing never dims (lo=%d)", lo);
	zassert_true(hi > 200, "breathing never brightens (hi=%d)", hi);
}

ZTEST(rgb_effects, test_rainbow_spreads_hue)
{
	struct remappr_rgb_sync s = {.effect = REMAPPR_RGB_RAINBOW, .hue = 0,
				     .sat = 255, .val = 255, .speed = 0,
				     .epoch_ms = 0};
	/* At a fixed instant, ends of a long strip differ (hue is spread). */
	struct remappr_rgb a = remappr_rgb_render(&s, 0, 32, 0);
	struct remappr_rgb b = remappr_rgb_render(&s, 16, 32, 0);

	zassert_false(rgb_eq(a, b));
}

ZTEST(rgb_effects, test_cycle_moves_over_time)
{
	struct remappr_rgb_sync s = {.effect = REMAPPR_RGB_CYCLE, .hue = 0,
				     .sat = 255, .val = 255, .speed = 200,
				     .epoch_ms = 0};
	struct remappr_rgb t0 = remappr_rgb_render(&s, 0, 1, 0);
	struct remappr_rgb t1 = remappr_rgb_render(&s, 0, 1, 500);

	zassert_false(rgb_eq(t0, t1));
}
