/*
 * Slider-binding suite (slider part design §4b): remappr_engine_slider()
 * resolves the TBL_SLIDER binding for the active layer. STEPS fires up / down
 * as one complete tap per step boundary crossed; LEVEL hands back the mapped
 * value (reversed when min > max); a slider no entry names is UNBOUND (the
 * caller's fallback applies), one with entries for other layers only is DONE.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over remappr_engine_slider, no abstraction

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[2];
static struct remappr_slider_binding sliders[3];
static struct remappr_keymap km;

/* Presses of @p usage across every captured report (each tap = one press). */
static uint16_t taps_of(uint8_t usage)
{
	uint16_t taps = 0U;
	bool down = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		const bool now = cap_has_key(i, usage);

		taps += (now && !down) ? 1U : 0U;
		down = now;
	}
	return taps;
}

static void start(uint8_t n)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 2,
		.num_positions = 1,
		.sliders = (n > 0U) ? sliders : NULL,
		.num_sliders = n,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

static enum remappr_slider_result slide(uint8_t slider, uint8_t from, uint8_t to,
					struct remappr_slider_level *lvl)
{
	const struct remappr_slider_move mv = {.slider = slider, .from = from, .to = to};

	return remappr_engine_slider(&g_eng, &mv, lvl);
}

static void steps_binding(uint8_t i, uint8_t layer, uint8_t steps)
{
	sliders[i] = (struct remappr_slider_binding){
		.slider = 0,
		.layer = layer,
		.kind = REMAPPR_SLIDER_KIND_STEPS,
		.arg = steps,
		.up = {.type = REMAPPR_BH_KEY, .tap = U_A},
		.down = {.type = REMAPPR_BH_KEY, .tap = U_B},
	};
}

ZTEST(slider, test_steps_fire_per_boundary)
{
	struct remappr_slider_level lvl;

	steps_binding(0, REMAPPR_SLIDER_ANY_LAYER, 10);
	start(1);

	zassert_equal(slide(0, 0, 0, &lvl), REMAPPR_SLIDER_DONE);
	zassert_equal(cap_count(), 0, "first report fires nothing");

	zassert_equal(slide(0, 0, 255, &lvl), REMAPPR_SLIDER_DONE);
	zassert_equal(taps_of(U_A), 10, "full travel up = 10 steps");
	zassert_equal(taps_of(U_B), 0);

	zassert_equal(slide(0, 255, 128, &lvl), REMAPPR_SLIDER_DONE);
	zassert_equal(taps_of(U_B), 5, "half way down = 5 steps");

	const uint16_t before = cap_count();

	zassert_equal(slide(0, 128, 130, &lvl), REMAPPR_SLIDER_DONE);
	zassert_equal(cap_count(), before, "inside one step: nothing");
	zassert_equal(cap_last()[0], 0, "no mods left held");
}

ZTEST(slider, test_unbound_direction_is_noop)
{
	struct remappr_slider_level lvl;

	steps_binding(0, REMAPPR_SLIDER_ANY_LAYER, 4);
	sliders[0].down = (struct remappr_behavior){0}; /* REMAPPR_BH_NONE */
	start(1);

	zassert_equal(slide(0, 255, 0, &lvl), REMAPPR_SLIDER_DONE);
	zassert_equal(cap_count(), 0, "down unbound");
}

ZTEST(slider, test_level_maps_range)
{
	struct remappr_slider_level lvl = {0};

	sliders[0] = (struct remappr_slider_binding){
		.slider = 0, .layer = REMAPPR_SLIDER_ANY_LAYER, .kind = REMAPPR_SLIDER_KIND_LEVEL,
		.arg = REMAPPR_SLIDER_TARGET_RGB_HUE, .min = 0, .max = 255,
	};
	sliders[1] = (struct remappr_slider_binding){
		.slider = 1, .layer = REMAPPR_SLIDER_ANY_LAYER, .kind = REMAPPR_SLIDER_KIND_LEVEL,
		.arg = REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, .min = 200, .max = 100,
	};
	start(2);

	zassert_equal(slide(0, 0, 255, &lvl), REMAPPR_SLIDER_LEVEL);
	zassert_equal(lvl.target, REMAPPR_SLIDER_TARGET_RGB_HUE);
	zassert_equal(lvl.value, 255);
	zassert_equal(slide(0, 0, 0, &lvl), REMAPPR_SLIDER_LEVEL);
	zassert_equal(lvl.value, 0);

	zassert_equal(slide(1, 0, 0, &lvl), REMAPPR_SLIDER_LEVEL);
	zassert_equal(lvl.value, 200, "reversed: bottom = min");
	zassert_equal(slide(1, 0, 255, &lvl), REMAPPR_SLIDER_LEVEL);
	zassert_equal(lvl.value, 100, "reversed: top = max");
	zassert_equal(slide(1, 0, 128, &lvl), REMAPPR_SLIDER_LEVEL);
	zassert_equal(lvl.value, 150);
	zassert_equal(cap_count(), 0, "LEVEL fires no behavior");
}

ZTEST(slider, test_unbound_and_layer_gated)
{
	struct remappr_slider_level lvl;

	steps_binding(0, 1, 4); /* layer 1 only */
	start(1);

	zassert_equal(slide(1, 0, 255, &lvl), REMAPPR_SLIDER_UNBOUND, "no entry names slider 1");
	zassert_equal(slide(0, 0, 255, &lvl), REMAPPR_SLIDER_DONE,
		      "named, nothing on layer 0: no fallback");
	zassert_equal(cap_count(), 0);

	start(0);
	zassert_equal(slide(0, 0, 255, &lvl), REMAPPR_SLIDER_UNBOUND, "no table");
}

ZTEST(slider, test_layer_specific_wins)
{
	struct remappr_slider_level lvl;

	steps_binding(0, REMAPPR_SLIDER_ANY_LAYER, 2);
	sliders[0].up.tap = U_D;
	steps_binding(1, 0, 2);
	start(2);

	zassert_equal(slide(0, 0, 255, &lvl), REMAPPR_SLIDER_DONE);
	zassert_equal(taps_of(U_A), 2, "layer-0 binding fires A");
	zassert_false(cap_key_ever(U_D), "any-layer binding shadowed on layer 0");
}

ZTEST_SUITE(slider, NULL, NULL, NULL, NULL, NULL);
