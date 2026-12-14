/*
 * Atomic keymap activation suite (§19): remappr_engine_set_keymap performs the
 * config-flush (force-resolve pending decisions + all-keys-up) before swapping
 * the keymap, so no behavior state straddles two configs, and bumps the
 * generation counter.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells_a[2];
static struct remappr_behavior cells_b[2];
static struct remappr_keymap km_a;
static struct remappr_keymap km_b;

static void build(void)
{
	memset(cells_a, 0, sizeof(cells_a));
	memset(cells_b, 0, sizeof(cells_b));
	/* km_a: pos0 = mod-tap (A / LSHIFT), pos1 = B. */
	cells_a[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP,
		.flavor = REMAPPR_TH_HOLD_PREFERRED,
		.tap = U_A, .hold = REMAPPR_MOD_LSHIFT, .tapping_term_ms = 200,
	};
	cells_a[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	km_a = (struct remappr_keymap){
		.cells = cells_a, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	/* km_b: pos0 = C, pos1 = D. */
	cells_b[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};
	cells_b[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_D};
	km_b = (struct remappr_keymap){
		.cells = cells_b, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km_a);
}

ZTEST(activation, test_generation_bumps)
{
	build();
	zassert_equal(remappr_engine_generation(&g_eng), 0);
	remappr_engine_set_keymap(&g_eng, &km_b);
	zassert_equal(remappr_engine_generation(&g_eng), 1);
	remappr_engine_set_keymap(&g_eng, &km_a);
	zassert_equal(remappr_engine_generation(&g_eng), 2);
}

ZTEST(activation, test_new_keymap_takes_effect)
{
	build();
	press(0, MS(0));
	zassert_true(cap_key_ever(U_A) || cap_count() == 0, "km_a pending");

	remappr_engine_set_keymap(&g_eng, &km_b);
	/* After activation, the same position uses km_b. */
	press(0, MS(1));
	zassert_true(cap_key_ever(U_C), "km_b pos0 -> C");
}

ZTEST(activation, test_flush_clears_held_keys)
{
	build();
	/* Hold a plain key down, then activate: must emit all-keys-up. */
	press(1, MS(0)); /* B down */
	zassert_true(cap_has_key(cap_count() - 1, U_B), "B held");

	remappr_engine_set_keymap(&g_eng, &km_b);
	zassert_equal(cap_last()[0], 0, "modifiers cleared");
	for (size_t i = 1; i < REMAPPR_KBD_NKRO_LEN; i++) {
		zassert_equal(cap_last()[i], 0, "all keys released on activation");
	}
}

ZTEST(activation, test_flush_force_resolves_pending)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	press(0, MS(0)); /* mod-tap undecided -> pending */
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	zassert_true(g_eng.pending.active, "decision pending");
#endif

	remappr_engine_set_keymap(&g_eng, &km_b);
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	zassert_false(g_eng.pending.active, "pending force-resolved on flush");
#endif
	/* Output is fully cleared after the all-keys-up flush. */
	zassert_equal(cap_last()[0], 0, "no stuck modifier");
}

ZTEST_SUITE(activation, NULL, NULL, NULL, NULL, NULL);
