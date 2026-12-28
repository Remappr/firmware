/*
 * Combo interceptor suite: fire on simultaneous press, flush on timeout, and
 * abort when a non-member key intervenes (§28 front-of-pipeline stage).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[3];
static const uint16_t combo_pos[] = {0, 1};
static struct remappr_combo combos[1];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};

	combos[0] = (struct remappr_combo){
		.positions = combo_pos,
		.num_positions = 2,
		.timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER,
		.output = {.type = REMAPPR_BH_KEY, .tap = U_X},
	};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 3,
		.combos = combos,
		.num_combos = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(combos, test_fires_on_simultaneous_press)
{
	build();
	press(0, MS(0));
	press(1, MS(10)); /* within 50 ms window => combo X */

	zassert_true(cap_key_ever(U_X), "combo emitted X");
	zassert_false(cap_key_ever(U_A), "member A suppressed");
	zassert_false(cap_key_ever(U_B), "member B suppressed");

	release(0, MS(20)); /* first member release ends the combo */
	zassert_equal(cap_last()[0], 0, "combo released");
	zassert_false(cap_has_key(cap_count() - 1, U_X), "X up");
}

ZTEST(combos, test_timeout_flushes_as_normal_keys)
{
	build();
	press(0, MS(0));
	tick(MS(60)); /* window elapsed without the second key */

	zassert_true(cap_key_ever(U_A), "lone member fell through to A");
	zassert_false(cap_key_ever(U_X), "combo did not fire");
}

ZTEST(combos, test_noncombo_key_aborts)
{
	build();
	press(0, MS(0));
	press(2, MS(10)); /* pos2 is not in the combo => abort + flush */

	zassert_true(cap_key_ever(U_A), "A flushed");
	zassert_true(cap_key_ever(U_C), "C emitted");
	zassert_false(cap_key_ever(U_X), "combo did not fire");
}

/* A tap-hold key that is in a combo, tapped inside the window: its release must
 * reach the decision its replayed press opens, or the hold comes later and stays. */
ZTEST(combos, test_member_tap_hold_tapped_in_the_window)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP, .tap = U_A, .hold = REMAPPR_MOD_LSHIFT,
	};
	press(0, MS(0));
	release(0, MS(20));
	zassert_true(cap_key_ever(U_A), "a tap");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A up");
	tick(MS(500));
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no hold afterwards");

	/* An earlier key's release ends the capture too; the tap-hold stays open. */
	press(2, MS(600));
	press(0, MS(610));
	release(2, MS(620));
	zassert_false(cap_has_key(cap_count() - 1, U_C), "C up at once");
	tick(MS(900));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "held past its term");
	release(0, MS(910));
	zassert_equal(cap_last()[0], 0, "released");
}

#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
/* A config swap ends what is open: @p first then @p second (0 = none) were typed, all
 * keys are up, and nothing comes later. */
static void swap_types(uint8_t first, uint8_t second)
{
	remappr_engine_quiesce(&g_eng);
	zassert_false(g_eng.pending.active, "no decision left");
	zassert_false(g_eng.combo_capturing, "no capture left");
	zassert_true(cap_key_ever(first), "first key typed");
	if (second != 0U) {
		uint16_t i = 0U;

		zassert_true(cap_key_ever(second), "second key typed");
		while (!cap_has_key(i, first)) {
			zassert_false(cap_has_key(i, second), "in the order pressed");
			i++;
		}
		zassert_false(cap_has_key(i, second), "in the order pressed");
	}
	const uint16_t n = cap_count();

	for (size_t i = 0U; i < REMAPPR_KBD_NKRO_LEN; i++) {
		zassert_equal(cap_last()[i], 0U, "all up");
	}
	tick(MS(1000));
	zassert_equal(cap_count(), n, "nothing afterwards");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "never held");
}

/* build() with keys 0 and 2 (A, C) also Shift when held; only the term decides that. */
static void build_swap(void)
{
	build();
	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP, .flavor = REMAPPR_TH_TAP_PREFERRED,
		.tap = U_A, .hold = REMAPPR_MOD_LSHIFT,
	};
	cells[2] = cells[0];
	cells[2].tap = U_C;
}

/* The replayed press opens a decision. */
ZTEST(combos, test_swap_while_a_tap_hold_is_captured)
{
	build_swap();
	press(0, MS(0));
	swap_types(U_A, 0U);
}

/* The decision holds back a combo key: ending it starts a capture. */
ZTEST(combos, test_swap_while_a_combo_key_waits_behind_a_decision)
{
	build_swap();
	press(2, MS(0));
	press(1, MS(10));
	swap_types(U_C, U_B);
}

/* Both in turn: the capture opens a decision, whose end captures the next key. */
ZTEST(combos, test_swap_while_a_tap_hold_and_a_key_are_captured)
{
	static const uint16_t three[] = {0, 1, 2};

	build_swap();
	combos[0].positions = three;
	combos[0].num_positions = ARRAY_SIZE(three);
	press(0, MS(0));
	press(1, MS(10));
	swap_types(U_A, U_B);
}

/* The decision holds back another one. */
ZTEST(combos, test_swap_while_two_tap_holds_are_down)
{
	build_swap();
	press(2, MS(0));
	press(0, MS(10));
	swap_types(U_C, U_A);
}
#endif

/* ---- a combo whose keys are part of a longer one --------------------------- */

/* 0+1 => X (listed first), 0+1+2 => D, 3+4 => E; key i types the i-th letter. */
static void build_longer(void)
{
	static struct remappr_behavior keys[6];
	static const uint16_t three[] = {0, 1, 2};
	static const uint16_t apart[] = {3, 4};
	static struct remappr_combo list[3];

	for (uint16_t i = 0; i < ARRAY_SIZE(keys); i++) {
		keys[i] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = 0x20U + i};
	}
	build();
	list[0] = combos[0];
	list[1] = (struct remappr_combo){
		.positions = three,
		.num_positions = 3,
		.timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER,
		.output = {.type = REMAPPR_BH_KEY, .tap = U_D},
	};
	list[2] = (struct remappr_combo){
		.positions = apart,
		.num_positions = 2,
		.timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER,
		.output = {.type = REMAPPR_BH_KEY, .tap = U_E},
	};
	km.cells = keys;
	km.num_positions = ARRAY_SIZE(keys);
	km.combos = list;
	km.num_combos = ARRAY_SIZE(list);
	eng_start(&km);
}

ZTEST(combos, test_longer_combo_wins)
{
	build_longer();
	press(0, MS(0));
	press(1, MS(10));
	zassert_equal(cap_count(), 0U, "0+1 waits for key 2");
	press(2, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_D), "0+1+2 fires at once");
	zassert_false(cap_key_ever(U_X), "not the shorter one");
	release(1, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_D), "D up");
	release(0, MS(40));
	release(2, MS(50));
	zassert_equal(cap_count(), 2U, "nothing else");
}

ZTEST(combos, test_shorter_combo_fires_at_the_window)
{
	build_longer();
	press(0, MS(0));
	press(1, MS(10));
	tick(MS(49));
	zassert_equal(cap_count(), 0U, "still waiting");
	tick(MS(50));
	zassert_true(cap_has_key(cap_count() - 1, U_X), "0+1 fires");
	press(2, MS(60)); /* too late for the longer one */
	tick(MS(110));
	zassert_true(cap_has_key(cap_count() - 1, 0x22), "key 2 types");
	zassert_false(cap_key_ever(U_D));
	release(0, MS(120));
	zassert_false(cap_has_key(cap_count() - 1, U_X), "X up");
}

ZTEST(combos, test_shorter_combo_fires_on_release)
{
	build_longer();
	press(0, MS(0));
	press(1, MS(10));
	release(0, MS(20));
	zassert_equal(cap_count(), 2U, "a complete tap");
	zassert_true(cap_has_key(0, U_X), "X down");
	zassert_false(cap_has_key(1, U_X), "X up with the key that ended it");
	release(1, MS(30));
	zassert_equal(cap_count(), 2U, "no key left over");
}

ZTEST(combos, test_shorter_combo_fires_on_another_key)
{
	build_longer();
	press(0, MS(0));
	press(1, MS(10));
	press(5, MS(20));
	zassert_true(cap_has_key(0, U_X), "X first");
	zassert_true(cap_has_key(1, 0x25), "then key 5");
	zassert_false(cap_key_ever(0x20), "no member types");
	zassert_false(cap_key_ever(0x21), "no member types");
}

ZTEST(combos, test_key_that_ends_the_wait_can_start_a_combo)
{
	build_longer();
	press(0, MS(0));
	press(1, MS(10));
	press(3, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_X), "X fires");
	press(4, MS(30));
	zassert_true(cap_has_key(cap_count() - 1, U_E), "and 3+4 still forms");
	zassert_false(cap_key_ever(0x23), "key 3 was captured");
}

ZTEST(combos, test_combo_without_a_longer_one_does_not_wait)
{
	build_longer();
	press(3, MS(0));
	press(4, MS(10));
	zassert_true(cap_has_key(0, U_E), "fires at its last key");
}

ZTEST(combos, test_waiting_combo_fires_on_a_config_swap)
{
	build_longer();
	press(0, MS(0));
	press(1, MS(10));
	remappr_engine_set_keymap(&g_eng, &km);
	zassert_true(cap_key_ever(U_X), "fired, not replayed as keys");
	zassert_false(cap_key_ever(0x20));
	zassert_false(cap_has_key(cap_count() - 1, U_X), "and nothing stays down");
}

ZTEST_SUITE(combos, NULL, NULL, NULL, NULL, NULL);
