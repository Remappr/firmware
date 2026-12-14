/*
 * Layers, layer-tap, momentary, TO, transparency, and sticky/one-shot suite.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/*
 * positions: 0 = MO(L1), 1 = A, 2 = B, 3 = TO(L1), 4 = sticky LSHIFT,
 *            5 = LAYER_TAP(tap=C, hold=L1)
 * layer 0 as above; layer 1 remaps pos1 -> X, pos2 -> TRANS (falls to B).
 */
#define NPOS 6
static struct remappr_behavior cells[2 * NPOS];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	/* layer 0 */
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_TO, .hold = 1};
	cells[4] = (struct remappr_behavior){.type = REMAPPR_BH_STICKY_MOD,
					     .hold = REMAPPR_MOD_LSHIFT};
	cells[5] = (struct remappr_behavior){.type = REMAPPR_BH_LAYER_TAP,
					     .flavor = REMAPPR_TH_HOLD_PREFERRED,
					     .tap = U_C, .hold = 1,
					     .tapping_term_ms = 200};
	/* layer 1 */
	cells[NPOS + 0] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cells[NPOS + 1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_X};
	cells[NPOS + 2] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cells[NPOS + 3] = (struct remappr_behavior){.type = REMAPPR_BH_TO, .hold = 0};
	cells[NPOS + 4] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cells[NPOS + 5] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 2,
		.num_positions = NPOS,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(layers, test_base_layer_keys)
{
	build();
	press(1, MS(0));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "pos1 -> A on base");
	release(1, MS(10));
}

ZTEST(layers, test_momentary_layer)
{
	build();
	press(0, MS(0));       /* hold MO(1) */
	press(1, MS(10));      /* pos1 now -> X */
	zassert_true(cap_key_ever(U_X), "remapped to X under MO");
	zassert_false(cap_key_ever(U_A), "base A not used");
	release(1, MS(20));
	release(0, MS(30));    /* layer popped */
	press(1, MS(40));      /* back to base -> A */
	zassert_true(cap_key_ever(U_A), "base restored");
}

ZTEST(layers, test_transparent_falls_through)
{
	build();
	press(0, MS(0));       /* MO(1) */
	press(2, MS(10));      /* layer1 pos2 is TRANS -> base B */
	zassert_true(cap_key_ever(U_B), "transparent cell falls to base B");
}

ZTEST(layers, test_to_switches_base)
{
	build();
	press(3, MS(0));       /* TO(1) */
	release(3, MS(10));
	press(1, MS(20));      /* base is now layer1 -> X */
	zassert_true(cap_key_ever(U_X), "TO switched base layer");
}

ZTEST(layers, test_layer_tap_tap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	press(5, MS(0));
	release(5, MS(50));    /* before term => tap C */
	zassert_true(cap_key_ever(U_C), "layer-tap tapped C");
	zassert_false(cap_key_ever(U_X), "layer not engaged");
}

ZTEST(layers, test_layer_tap_hold)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	press(5, MS(0));
	press(1, MS(50));      /* interrupt => hold => layer1 => X */
	zassert_true(cap_key_ever(U_X), "layer-tap held engaged layer");
	zassert_false(cap_key_ever(U_C), "no tap C");
}

ZTEST(layers, test_sticky_mod_one_shot)
{
	build();
	press(4, MS(0));       /* arm one-shot shift */
	release(4, MS(10));
	press(1, MS(20));      /* A gets shift */
	bool shifted = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, U_A) && (cap_mods(i) & REMAPPR_MOD_LSHIFT)) {
			shifted = true;
		}
	}
	zassert_true(shifted, "one-shot shift applied to next key");
	release(1, MS(30));    /* sticky consumed + cleared */
	press(2, MS(40));      /* B unshifted */
	bool b_shift = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, U_B) && (cap_mods(i) & REMAPPR_MOD_LSHIFT)) {
			b_shift = true;
		}
	}
	zassert_false(b_shift, "one-shot not applied to second key");
}

ZTEST_SUITE(layers, NULL, NULL, NULL, NULL, NULL);
