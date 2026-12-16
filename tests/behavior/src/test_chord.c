/*
 * Chord + alt-repeat suite (§5.2-A / §5.2-D). &mods (REMAPPR_BH_KEY_MODS) holds a
 * modifier mask while its key is down (a one-slot chord, emitted in one report);
 * &altrepeat (REMAPPR_BH_ALT_REPEAT) emits the directional opposite of the last
 * emitted key (Left<->Right, Up<->Down, …) with the mods that were live with it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* Directional usages (Keyboard/Keypad page) exercised by the alt-repeat pairs. */
#define U_RIGHT 0x4F
#define U_LEFT  0x50

/* ---- &mods chord (§5.2-A) ------------------------------------------------ */

/* L0: pos0 = &mods LCTRL + C ; pos1 = &key A. */
static struct remappr_behavior md_cells[2];
static struct remappr_keymap md_km;

static void build_mods(void)
{
	memset(md_cells, 0, sizeof(md_cells));
	md_cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_KEY_MODS, .tap = U_C, .hold = REMAPPR_MOD_LCTRL};
	md_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	md_km = (struct remappr_keymap){
		.cells = md_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&md_km);
}

ZTEST(chord, test_mods_emits_chord_in_one_report)
{
	build_mods();

	press(0, MS(0)); /* Ctrl+C together, in one settled report */
	zassert_true(cap_has_key(cap_count() - 1, U_C), "C is down");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LCTRL, "Ctrl asserted alongside C");

	release(0, MS(10));
	zassert_false(cap_has_key(cap_count() - 1, U_C), "C released");
	zassert_equal(cap_last()[0], 0, "Ctrl released with it");
}

ZTEST(chord, test_mods_does_not_leak_modifier)
{
	build_mods();

	press(0, MS(0)); /* Ctrl+C */
	release(0, MS(10));
	press(1, MS(20)); /* plain A — must NOT carry Ctrl */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A down");
	zassert_equal(cap_last()[0], 0, "no stuck Ctrl from the chord");
	release(1, MS(30));
}

/* ---- &altrepeat (§5.2-D) ------------------------------------------------- */

/* L0: pos0 = &key Right ; pos1 = &altrepeat ; pos2 = &key A (no pair). */
static struct remappr_behavior ar_cells[3];
static struct remappr_keymap ar_km;

static void build_altrepeat(void)
{
	memset(ar_cells, 0, sizeof(ar_cells));
	ar_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_RIGHT};
	ar_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_ALT_REPEAT};
	ar_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	ar_km = (struct remappr_keymap){
		.cells = ar_cells, .num_layers = 1, .num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	eng_start(&ar_km);
}

ZTEST(chord, test_altrepeat_emits_opposite)
{
	build_altrepeat();

	press(0, MS(0)); /* Right */
	release(0, MS(10));
	press(1, MS(20)); /* alt-repeat -> Left */
	zassert_true(cap_has_key(cap_count() - 1, U_LEFT), "alt of Right is Left");
	zassert_false(cap_has_key(cap_count() - 1, U_RIGHT), "not Right");
	release(1, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_LEFT), "released cleanly");
}

ZTEST(chord, test_altrepeat_flips_each_time)
{
	build_altrepeat();

	press(0, MS(0)); /* Right */
	release(0, MS(10));
	press(1, MS(20)); /* -> Left (now the most recent key) */
	zassert_true(cap_has_key(cap_count() - 1, U_LEFT), "first alt -> Left");
	release(1, MS(30));
	press(1, MS(40)); /* last was Left -> Right */
	zassert_true(cap_has_key(cap_count() - 1, U_RIGHT), "second alt flips to Right");
	release(1, MS(50));
}

ZTEST(chord, test_altrepeat_unmapped_is_noop)
{
	build_altrepeat();

	press(2, MS(0)); /* A — no directional pair */
	release(2, MS(10));
	uint16_t before = cap_count();

	press(1, MS(20)); /* alt-repeat -> nothing to emit */
	zassert_equal(cap_count(), before, "unmapped last key emits nothing");
	release(1, MS(30));
}

ZTEST(chord, test_altrepeat_before_any_key_is_noop)
{
	build_altrepeat();

	press(1, MS(0)); /* nothing emitted yet */
	release(1, MS(10));
	zassert_equal(cap_last()[0], 0, "no phantom mod");
	zassert_false(cap_key_ever(U_LEFT), "no phantom key");
}

#if CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0
ZTEST(chord, test_custom_altrepeat_replaces_defaults)
{
	build_altrepeat();
	ar_km.custom_alt_repeat = true;
	ar_km.num_alt_pairs = 1;
	ar_km.alt_pairs[0][0] = U_RIGHT;
	ar_km.alt_pairs[0][1] = U_A;
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_A));
	release(1, MS(30));
	press(1, MS(40));
	zassert_true(cap_has_key(cap_count() - 1, U_RIGHT));
	release(1, MS(50));
	ar_km.num_alt_pairs = 0;
	press(1, MS(60));
	release(1, MS(70));
	zassert_false(cap_key_ever(U_LEFT));
}
#endif

ZTEST_SUITE(chord, NULL, NULL, NULL, NULL, NULL);
