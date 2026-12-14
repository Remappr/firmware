/*
 * Layer-family suite (§5.2-B): &layermod (momentary layer + held mods),
 * &taptoggle (tap = toggle the layer, hold = momentary), &layerlock (pin the
 * current top layer until re-pressed), &setbasesaved (set the base layer and
 * fire the persist callback). One 2-layer keymap; L1 pos1 = B, L0 pos1 = A.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

enum {
	POS_LAYERMOD,
	POS_KEY,
	POS_TAPTOGGLE,
	POS_MOMENTARY,
	POS_LAYERLOCK,
	POS_SETBASE,
	NUM_POS,
};

static struct remappr_behavior lv_cells[2 * NUM_POS];
static struct remappr_keymap lv_km;

static uint8_t g_saved_base;
static int g_saved_calls;

static void base_saved(void *user, uint8_t base)
{
	(void)user;
	g_saved_base = base;
	g_saved_calls++;
}

static void build_layer_verbs(void)
{
	memset(lv_cells, 0, sizeof(lv_cells));

	/* L0: the layer verbs. */
	lv_cells[POS_LAYERMOD] = (struct remappr_behavior){
		.type = REMAPPR_BH_LAYER_MOD, .hold = 1, .tap = REMAPPR_MOD_LSHIFT};
	lv_cells[POS_KEY] =
		(struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	lv_cells[POS_TAPTOGGLE] = (struct remappr_behavior){
		.type = REMAPPR_BH_LAYER_TAP_TOGGLE, .hold = 1};
	lv_cells[POS_MOMENTARY] =
		(struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	lv_cells[POS_LAYERLOCK] =
		(struct remappr_behavior){.type = REMAPPR_BH_LAYER_LOCK};
	lv_cells[POS_SETBASE] =
		(struct remappr_behavior){.type = REMAPPR_BH_TO_SAVED, .hold = 1};

	/* L1: pos1 = B; everything else transparent (falls through to L0). */
	for (int i = 0; i < NUM_POS; i++) {
		lv_cells[NUM_POS + i].type = REMAPPR_BH_TRANS;
	}
	lv_cells[NUM_POS + POS_KEY] =
		(struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	lv_km = (struct remappr_keymap){
		.cells = lv_cells, .num_layers = 2, .num_positions = NUM_POS,
		.default_tapping_term_ms = 200,
	};
	g_saved_base = 0xFF;
	g_saved_calls = 0;
	eng_start(&lv_km);
}

ZTEST(layer_verbs, test_layermod_pushes_layer_and_mods)
{
	build_layer_verbs();

	press(POS_LAYERMOD, MS(0)); /* layer 1 active + LSHIFT held */
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "mods asserted on press");
	press(POS_KEY, MS(10)); /* layer 1 -> B, shifted */
	zassert_true(cap_has_key(cap_count() - 1, U_B), "layer-1 key is B");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "B carries Shift");
	release(POS_KEY, MS(20));
	release(POS_LAYERMOD, MS(30));
	zassert_equal(cap_last()[0], 0, "mods cleared with the layer");
	press(POS_KEY, MS(40)); /* base again -> A */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "base key is A");
	release(POS_KEY, MS(50));
}

ZTEST(layer_verbs, test_taptoggle_tap_toggles_layer)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build_layer_verbs();

	press(POS_TAPTOGGLE, MS(0));
	release(POS_TAPTOGGLE, MS(10)); /* quick tap -> toggle L1 on */
	press(POS_KEY, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_B), "toggled on -> B");
	release(POS_KEY, MS(30));

	press(POS_TAPTOGGLE, MS(40));
	release(POS_TAPTOGGLE, MS(50)); /* second tap -> toggle L1 off */
	press(POS_KEY, MS(60));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "toggled off -> A");
	release(POS_KEY, MS(70));
}

ZTEST(layer_verbs, test_taptoggle_hold_is_momentary)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build_layer_verbs();

	press(POS_TAPTOGGLE, MS(0));
	tick(MS(250)); /* past the term -> hold = momentary L1 */
	press(POS_KEY, MS(260));
	zassert_true(cap_has_key(cap_count() - 1, U_B), "hold -> momentary B");
	release(POS_KEY, MS(270));
	release(POS_TAPTOGGLE, MS(280)); /* pops the momentary layer */
	press(POS_KEY, MS(290));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "released -> base A");
	release(POS_KEY, MS(300));
}

ZTEST(layer_verbs, test_layerlock_pins_top_layer)
{
	build_layer_verbs();

	press(POS_MOMENTARY, MS(0)); /* momentary L1 */
	press(POS_LAYERLOCK, MS(10)); /* pin the current top layer (L1) */
	release(POS_LAYERLOCK, MS(20));
	release(POS_MOMENTARY, MS(30)); /* momentary up, but L1 stays locked */
	press(POS_KEY, MS(40));
	zassert_true(cap_has_key(cap_count() - 1, U_B), "locked L1 -> B");
	release(POS_KEY, MS(50));

	press(POS_LAYERLOCK, MS(60)); /* unlock */
	release(POS_LAYERLOCK, MS(70));
	press(POS_KEY, MS(80));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "unlocked -> base A");
	release(POS_KEY, MS(90));
}

ZTEST(layer_verbs, test_setbasesaved_switches_and_persists)
{
	build_layer_verbs();
	remappr_engine_set_base_persist_cb(&g_eng, base_saved, NULL);

	press(POS_SETBASE, MS(0)); /* base -> L1, persist fires */
	release(POS_SETBASE, MS(10));
	zassert_equal(g_saved_calls, 1, "persist callback fired once");
	zassert_equal(g_saved_base, 1, "persisted base layer 1");

	press(POS_KEY, MS(20)); /* new base is L1 -> B */
	zassert_true(cap_has_key(cap_count() - 1, U_B), "new base L1 -> B");
	release(POS_KEY, MS(30));
}

ZTEST_SUITE(layer_verbs, NULL, NULL, NULL, NULL, NULL);
