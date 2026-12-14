/*
 * Caps-word suite (§44.3): REMAPPR_BH_CAPS_WORD toggles a modal state in which
 * the shared output path auto-applies LSHIFT to letters (a-z) and lets digits /
 * minus / backspace / delete continue the word. The first non-continuation key
 * (e.g. space) ends the mode and is itself emitted unshifted. The shift is owned
 * by the letter's position, so it clears when that key releases.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_SPACE 0x2C

/* pos0 = CAPS_WORD, pos1 = A, pos2 = SPACE, pos3 = '1'. */
static struct remappr_behavior cw_cells[4];
static struct remappr_keymap cw_km;

static void build_caps_word(void)
{
	memset(cw_cells, 0, sizeof(cw_cells));
	cw_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_CAPS_WORD};
	cw_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cw_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY,
						.tap = U_SPACE};
	cw_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_1};
	cw_km = (struct remappr_keymap){
		.cells = cw_cells, .num_layers = 1, .num_positions = 4,
		.default_tapping_term_ms = 200,
	};
	eng_start(&cw_km);
}

ZTEST(caps_word, test_letters_get_shifted)
{
	build_caps_word();

	press(0, MS(0)); /* enable caps_word */
	release(0, MS(5));

	press(1, MS(10)); /* A -> Shift+A */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A emitted");
	zassert_equal(cap_mods(cap_count() - 1), REMAPPR_MOD_LSHIFT,
		      "letter auto-shifted");
	release(1, MS(15));
	zassert_equal(cap_last()[0], 0, "shift clears with the key");
}

ZTEST(caps_word, test_idle_timeout_exits_word)
{
	build_caps_word();
	cw_km.caps_word_idle_ms = 1000; /* auto-exit after 1s idle */
	eng_start(&cw_km);

	press(0, MS(0)); /* enable caps_word */
	release(0, MS(5));
	press(1, MS(10)); /* A shifted; arms the idle deadline at ~1010ms */
	release(1, MS(15));

	tick(MS(1011)); /* idle past the deadline => caps-word auto-exits */

	press(1, MS(1100)); /* A again: word exited => plain, unshifted */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A emitted");
	zassert_equal(cap_mods(cap_count() - 1), 0,
		      "caps-word timed out, no shift");
	release(1, MS(1105));
}

ZTEST(caps_word, test_activity_keeps_word_alive)
{
	build_caps_word();
	cw_km.caps_word_idle_ms = 1000;
	eng_start(&cw_km);

	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10)); /* deadline ~1010ms */
	release(1, MS(15));

	tick(MS(800)); /* still inside the idle window */
	press(1, MS(900)); /* kept alive + re-arms deadline to ~1900ms */
	zassert_equal(cap_mods(cap_count() - 1), REMAPPR_MOD_LSHIFT,
		      "still in caps-word");
	release(1, MS(905));

	tick(MS(1500)); /* < 1900ms: activity kept the word alive */
	press(1, MS(1600));
	zassert_equal(cap_mods(cap_count() - 1), REMAPPR_MOD_LSHIFT,
		      "activity kept caps-word alive");
	release(1, MS(1605));
}

ZTEST(caps_word, test_space_ends_word_unshifted)
{
	build_caps_word();

	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10)); /* A shifted */
	release(1, MS(15));

	press(2, MS(20)); /* SPACE: non-continuation -> ends word, no shift */
	zassert_true(cap_has_key(cap_count() - 1, U_SPACE), "space emitted");
	zassert_equal(cap_mods(cap_count() - 1), 0, "space not shifted");
	release(2, MS(25));

	press(1, MS(30)); /* A again: word ended -> plain A */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A emitted");
	zassert_equal(cap_mods(cap_count() - 1), 0, "no shift after word ends");
	release(1, MS(35));
}

ZTEST(caps_word, test_second_press_toggles_off)
{
	build_caps_word();

	press(0, MS(0)); /* on  */
	release(0, MS(5));
	press(0, MS(10)); /* off */
	release(0, MS(15));

	press(1, MS(20)); /* A -> unshifted */
	zassert_equal(cap_mods(cap_count() - 1), 0, "toggled off => no shift");
	release(1, MS(25));
}

ZTEST(caps_word, test_digit_continues_without_shift)
{
	build_caps_word();

	press(0, MS(0));
	release(0, MS(5));

	press(3, MS(10)); /* '1': continuation, no shift, word stays active */
	zassert_true(cap_has_key(cap_count() - 1, U_1), "digit emitted");
	zassert_equal(cap_mods(cap_count() - 1), 0, "digit not shifted");
	release(3, MS(15));

	press(1, MS(20)); /* still active -> A shifted */
	zassert_equal(cap_mods(cap_count() - 1), REMAPPR_MOD_LSHIFT,
		      "word survived the digit");
	release(1, MS(25));
}

ZTEST_SUITE(caps_word, NULL, NULL, NULL, NULL, NULL);
