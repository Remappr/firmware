/*
 * Toggle suite (§43.6): REMAPPR_BH_TOGGLE_LAYER flips a layer in/out of the
 * active stack on each press (persists across the key's release); a second
 * press toggles it off. REMAPPR_BH_KEY_TOGGLE locks a usage down, a second
 * press releases it. Both survive the toggling key's release and are dropped on
 * a config flush.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* ---- toggle-layer: 2 layers × 2 positions ------------------------------- */

static struct remappr_behavior tl_cells[4];
static struct remappr_keymap tl_km;

static void build_toggle_layer(void)
{
	memset(tl_cells, 0, sizeof(tl_cells));
	/* L0: pos0 = TG(1), pos1 = A.  L1: pos0 = TRANS, pos1 = B. */
	tl_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_TOGGLE_LAYER,
						.hold = 1};
	tl_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	tl_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	tl_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	tl_km = (struct remappr_keymap){
		.cells = tl_cells, .num_layers = 2, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&tl_km);
}

ZTEST(toggle, test_toggle_layer_on_and_off)
{
	build_toggle_layer();

	press(0, MS(0)); /* toggle layer 1 ON (persists) */
	release(0, MS(5));
	press(1, MS(10)); /* layer-1 pos1 = B */
	release(1, MS(20));
	zassert_true(cap_key_ever(U_B), "layer toggled on => B");
	zassert_false(cap_key_ever(U_A), "A must not fire while toggled");

	press(0, MS(30)); /* layer-1 pos0 = TRANS -> base TG -> toggle OFF */
	release(0, MS(35));
	press(1, MS(40)); /* back on base: pos1 = A */
	release(1, MS(50));
	zassert_true(cap_key_ever(U_A), "toggled off => A");
}

/* ---- key-toggle: 1 layer × 1 position ----------------------------------- */

static struct remappr_behavior kt_cells[1];
static struct remappr_keymap kt_km;

static void build_key_toggle(uint16_t usage)
{
	memset(kt_cells, 0, sizeof(kt_cells));
	kt_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY_TOGGLE,
						.tap = usage};
	kt_km = (struct remappr_keymap){
		.cells = kt_cells, .num_layers = 1, .num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&kt_km);
}

ZTEST(toggle, test_key_toggle_locks_then_releases)
{
	build_key_toggle(U_A);

	press(0, MS(0));
	release(0, MS(10)); /* A stays down after the physical release */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A locked on");

	press(0, MS(20)); /* second press toggles it off */
	release(0, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(toggle, test_key_toggle_modifier)
{
	build_key_toggle(U_LSHIFT);

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "Shift locked on");

	press(0, MS(20));
	release(0, MS(30));
	zassert_equal(cap_last()[0], 0, "Shift released");
}

ZTEST(toggle, test_config_flush_clears_locked_key)
{
	static struct remappr_behavior cells2[1];
	static struct remappr_keymap km2;

	build_key_toggle(U_A);
	press(0, MS(0));
	release(0, MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A locked on");

	cells2[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	km2 = (struct remappr_keymap){
		.cells = cells2, .num_layers = 1, .num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	remappr_engine_set_keymap(&g_eng, &km2);
	zassert_false(cap_has_key(cap_count() - 1, U_A), "flush released A");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST_SUITE(toggle, NULL, NULL, NULL, NULL, NULL);
