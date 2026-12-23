/*
 * Tap-dance suite (§43.4): REMAPPR_BH_TAP_DANCE counts taps of one position
 * within the inter-tap window and fires sub[count-1] (clamped) as a complete
 * tap, via the §43.3 sub-behavior invocation primitive. Covers single/double/
 * over-count taps, window timeout, and interrupt-by-other-key resolution.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* pos0 = tap-dance (1 tap => A, 2+ taps => B); pos1 = plain C (interrupter). */
static struct remappr_behavior cells[2];
static struct remappr_behavior subs[2];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	memset(subs, 0, sizeof(subs));

	subs[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	subs[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_TAP_DANCE,
		.tapping_term_ms = 200,
		.sub_index = 0,
		.sub_count = 2,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 2,
		.subs = subs,
		.num_subs = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(tap_dance, test_single_tap_then_timeout)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	tick(MS(250)); /* window lapses => fire sub[0] = A */

	zassert_true(cap_key_ever(U_A), "1 tap => A");
	zassert_false(cap_key_ever(U_B), "B must not fire");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(tap_dance, test_double_tap)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(0, MS(20));
	release(0, MS(30));
	tick(MS(250)); /* fire sub[1] = B */

	zassert_true(cap_key_ever(U_B), "2 taps => B");
	zassert_false(cap_key_ever(U_A), "A must not fire");
}

ZTEST(tap_dance, test_over_count_clamps_to_last)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(0, MS(20));
	release(0, MS(30));
	press(0, MS(40));
	release(0, MS(50));
	tick(MS(250)); /* 3 taps, only 2 subs => clamp to sub[1] = B */

	zassert_true(cap_key_ever(U_B), "3 taps clamp to last sub B");
	zassert_false(cap_key_ever(U_A), "A must not fire");
}

ZTEST(tap_dance, test_tap_resets_window)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	tick(MS(150));      /* still within window: no fire yet */
	zassert_false(cap_key_ever(U_A), "window not lapsed");
	zassert_false(cap_key_ever(U_B), "window not lapsed");

	press(0, MS(160));  /* second tap re-arms the window */
	release(0, MS(170));
	tick(MS(400));      /* now lapses => B */
	zassert_true(cap_key_ever(U_B), "second tap inside window => B");
}

ZTEST(tap_dance, test_interrupt_resolves_then_passes_key)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20)); /* other key ends the dance (1 tap => A), then C */

	zassert_true(cap_key_ever(U_A), "interrupt resolves single tap => A");
	zassert_true(cap_key_ever(U_C), "interrupting key still registers");

	/* A must appear before C in the settled trace. */
	int a_at = -1, c_at = -1;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (a_at < 0 && cap_has_key(i, U_A)) {
			a_at = i;
		}
		if (c_at < 0 && cap_has_key(i, U_C)) {
			c_at = i;
		}
	}
	zassert_true(a_at >= 0 && c_at >= 0 && a_at < c_at, "A fires before C");

	release(1, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_C), "C released");
}

/* ---- the last tap held ------------------------------------------------------ */

ZTEST(tap_dance, test_key_held_until_the_release)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(0, MS(20));
	tick(MS(250)); /* window lapses with the second tap held => B */

	zassert_true(cap_has_key(cap_count() - 1, U_B), "B down");
	release(0, MS(400));
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B up with the key");
	zassert_false(cap_key_ever(U_A), "A must not fire");
}

ZTEST(tap_dance, test_modifier_held_for_another_key)
{
	build();
	subs[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_LSHIFT};
	press(0, MS(0));
	press(1, MS(20)); /* ends the dance while its key is down */

	zassert_true(cap_has_key(cap_count() - 1, U_C), "C");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "under the held Shift");
	release(1, MS(30));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "still held");
	release(0, MS(40));
	zassert_equal(cap_last()[0], 0, "gone with its key");
}

ZTEST(tap_dance, test_layer_held)
{
	static struct remappr_behavior two_layers[4];

	build();
	two_layers[0] = cells[0];
	two_layers[1] = cells[1];
	two_layers[2] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	two_layers[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_D};
	km.cells = two_layers;
	km.num_layers = 2;
	subs[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	press(0, MS(0));
	tick(MS(250));
	press(1, MS(260));
	zassert_true(cap_has_key(cap_count() - 1, U_D), "layer 1 while the key is down");
	release(1, MS(270));
	release(0, MS(280));
	press(1, MS(290));
	zassert_true(cap_has_key(cap_count() - 1, U_C), "layer 0 after it");
}

/* A held dance can pick a tap-hold; a config swap must not leave that open. */
ZTEST(tap_dance, test_held_tap_hold_and_a_config_swap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	subs[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP, .tap = U_A, .hold = REMAPPR_MOD_LSHIFT,
	};
	press(0, MS(0));
	remappr_engine_set_keymap(&g_eng, &km);
	zassert_false(remappr_engine_next_deadline(&g_eng, MS(0), NULL), "nothing open");
	tick(MS(500));
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no hold later");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "nothing down");
}

/* What only borrows a position still gets a complete tap. */
ZTEST(tap_dance, test_combo_and_leader_fire_a_complete_tap)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_COMBOS);
	static const uint16_t both[] = {0, 1};
	static const uint8_t seq[] = {U_C};
	static struct remappr_combo combo;
	static struct remappr_leader_seq leader;
	struct remappr_behavior dance;

	build();
	dance = cells[0];
	combo = (struct remappr_combo){
		.positions = both, .num_positions = 2, .timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER, .output = dance,
	};
	km.combos = &combo;
	km.num_combos = 1;
	press(0, MS(0));
	press(1, MS(10)); /* both stay down */
	zassert_true(cap_key_ever(U_A), "the combo's dance");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "a complete tap");

	build();
	leader = (struct remappr_leader_seq){
		.usages = seq, .num_usages = 1, .output = dance,
	};
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_LEADER};
	km.leaders = &leader;
	km.num_leaders = 1;
	press(0, MS(0)); /* the leader key stays down */
	press(1, MS(10));
	tick(MS(300));
	zassert_true(cap_key_ever(U_A), "the sequence's dance");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "a complete tap");
}

ZTEST_SUITE(tap_dance, NULL, NULL, NULL, NULL, NULL);
