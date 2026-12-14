/*
 * Slider-binding decode suite (slider part design §4b): TBL_SLIDER decodes into
 * the keymap's sliders[] pool (STEPS outputs resolved by BEHAVIOR index like
 * the encoder table's), the table is optional, and the final gate refuses an
 * unknown kind or target, a step count outside 1..100, a non-zero reserved
 * field, an out-of-range output index, an over-cap count and a short table.
 * remappr_config_sliders_check refuses a slider past the image's count.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the TBL_SLIDER decoder, no abstraction

#include "blob_builder.h"
#include <zephyr/ztest.h>

#define U_A  0x04
#define U_B  0x05
#define NONE REMAPPR_SLIDER_BH_NONE
#define ANY  REMAPPR_SLIDER_ANY_LAYER
#define LVL  REMAPPR_SLIDER_KIND_LEVEL
#define STP  REMAPPR_SLIDER_KIND_STEPS
#define BRI  REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS
#define HUE  REMAPPR_SLIDER_TARGET_RGB_HUE

static struct remappr_behavior g_behaviors[4];
static struct remappr_behavior g_cells[8];
static struct remappr_slider_binding g_sliders[3];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors,
	.behaviors_cap = 4,
	.cells = g_cells,
	.cells_cap = 8,
	.sliders = g_sliders,
	.sliders_cap = 3,
};

/* One slider table entry for build(). */
struct entry {
	uint8_t head[6];
	uint16_t up, down;
};

static struct bb g_b;

/* 2 layers x 1 position; behaviors 0/1 = KEY A/B; then @p n slider entries
 * (n < 0: no slider table; the header's count may claim @p claim > n). */
static const struct bb *build(const struct entry *e, int n, int claim)
{
	static const uint16_t binds[2] = {0, 0};

	bb_init(&g_b);
	bb_layer(&g_b, 2, 1, 200, 0);
	bb_behaviors_begin(&g_b, 2);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behaviors_end(&g_b);
	bb_bindings(&g_b, binds, 2);
	if (n >= 0) {
		bb_sliders_begin(&g_b, (uint16_t)claim);
		for (int i = 0; i < n; i++) {
			bb_slider(&g_b, e[i].head, e[i].up, e[i].down);
		}
		bb_sliders_end(&g_b);
	}
	bb_finalize(&g_b, 2, 1, 1);
	return &g_b;
}

static int decode(const struct entry *e, int n, struct remappr_keymap *km)
{
	const struct bb *b = build(e, n, n);

	return remappr_config_decode_keymap(b->buf, b->len, &pools, km);
}

ZTEST(blob_slider, test_decode_level_and_steps)
{
	static const struct entry e[] = {
		{{0, ANY, LVL, BRI, 10, 200}, NONE, NONE},
		{{1, 1, STP, 20, 0, 0}, 0, 1},
		{{1, ANY, STP, 5, 0, 0}, NONE, 1},
	};
	struct remappr_keymap km;

	zassert_equal(decode(e, 3, &km), REMAPPR_CONFIG_OK);
	zassert_equal(km.num_sliders, 3);
	zassert_not_null(km.sliders);
	zassert_equal(km.sliders[0].kind, LVL);
	zassert_equal(km.sliders[0].arg, BRI);
	zassert_equal(km.sliders[0].min, 10);
	zassert_equal(km.sliders[0].max, 200);
	zassert_equal(km.sliders[0].up.type, REMAPPR_BH_NONE);
	zassert_equal(km.sliders[1].slider, 1);
	zassert_equal(km.sliders[1].layer, 1);
	zassert_equal(km.sliders[1].arg, 20);
	zassert_equal(km.sliders[1].up.tap, U_A);
	zassert_equal(km.sliders[1].down.tap, U_B);
	zassert_equal(km.sliders[2].up.type, REMAPPR_BH_NONE, "unbound up");
}

ZTEST(blob_slider, test_table_optional)
{
	struct remappr_keymap km;

	zassert_equal(decode(NULL, -1, &km), REMAPPR_CONFIG_OK);
	zassert_equal(km.num_sliders, 0);
	zassert_is_null(km.sliders);
}

ZTEST(blob_slider, test_refuses_bad_entries)
{
	static const struct entry bad[] = {
		{{0, ANY, 0, BRI, 0, 255}, NONE, NONE},   /* kind 0 */
		{{0, ANY, 3, BRI, 0, 255}, NONE, NONE},   /* kind 3 */
		{{0, ANY, LVL, 0, 0, 255}, NONE, NONE},   /* target 0 */
		{{0, ANY, LVL, 3, 0, 255}, NONE, NONE},   /* target 3 */
		{{0, ANY, LVL, HUE, 0, 255}, 0, NONE},    /* LEVEL with a behavior */
		{{0, ANY, STP, 0, 0, 0}, 0, 1},           /* 0 steps */
		{{0, ANY, STP, 101, 0, 0}, 0, 1},         /* 101 steps */
		{{0, ANY, STP, 10, 1, 0}, 0, 1},          /* reserved min */
	};
	struct remappr_keymap km;

	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		zassert_equal(decode(&bad[i], 1, &km), REMAPPR_CONFIG_ERR_BOUNDS, "entry %zu", i);
	}
}

ZTEST(blob_slider, test_output_index_out_of_range)
{
	static const struct entry e = {{0, ANY, STP, 10, 0, 0}, 5, 1};
	struct remappr_keymap km;

	zassert_equal(decode(&e, 1, &km), REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST(blob_slider, test_over_cap_and_short)
{
	static const struct entry e[4] = {
		{{0, ANY, STP, 10, 0, 0}, 0, 1}, {{0, 0, STP, 10, 0, 0}, 0, 1},
		{{0, 1, STP, 10, 0, 0}, 0, 1},   {{1, ANY, STP, 10, 0, 0}, 0, 1},
	};
	struct remappr_keymap km;
	const struct bb *b;

	zassert_equal(decode(e, 4, &km), REMAPPR_CONFIG_ERR_BOUNDS, "4 > cap 3");
	b = build(e, 1, 2); /* claims 2, carries 1 */
	zassert_equal(remappr_config_decode_keymap(b->buf, b->len, &pools, &km),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
	zassert_equal(remappr_config_sliders_check(b->buf, b->len, 4),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(blob_slider, test_check_slider_count)
{
	static const struct entry e[] = {
		{{0, ANY, STP, 10, 0, 0}, 0, 1},
		{{1, ANY, LVL, BRI, 0, 255}, NONE, NONE},
	};
	const struct bb *b = build(e, 2, 2);

	zassert_equal(remappr_config_sliders_check(b->buf, b->len, 2), REMAPPR_CONFIG_OK);
	zassert_equal(remappr_config_sliders_check(b->buf, b->len, 1),
		      REMAPPR_CONFIG_ERR_REFERENCE, "slider 1 of 1");
	b = build(NULL, -1, 0);
	zassert_equal(remappr_config_sliders_check(b->buf, b->len, 0), REMAPPR_CONFIG_OK,
		      "absent table");
}

ZTEST_SUITE(blob_slider, NULL, NULL, NULL, NULL, NULL);
