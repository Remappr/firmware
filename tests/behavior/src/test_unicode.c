/*
 * Unicode emitter suite (§5.2-E): REMAPPR_BH_UNICODE types the codepoint as the
 * host input method's keystroke sequence, played through the ordinary macro
 * player. Covers the four modes' sequences, the zero-padding to 4 hex digits,
 * the default (NONE) staying silent, that the sink callback fires either way,
 * and that nothing is left held after playback.
 *
 * With macro_default_wait_ms = 0 the player runs the whole sequence inside the
 * press, so these suites need no ticks.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* Usages the sequences use, beyond the ones test_common.h already names. */
#define U_9        0x26
#define U_0        0x27
#define U_U        0x18
#define U_ENTER    0x28
#define U_KP_PLUS  0x57
#define U_KP_0     0x62
#define U_LALT     0xE2
#define U_RALT     0xE6

#define MOD_LCTRL  0x01
#define MOD_LSHIFT 0x02
#define MOD_LALT   0x04
#define MOD_RALT   0x40

/* U+00E9 (é): hex digits 0, 0, e, 9 — exercises the zero padding too. */
#define CP_EACUTE 0x00E9

static struct remappr_behavior uni_cells[1];
static struct remappr_keymap uni_km;

static uint32_t g_uni_calls;
static uint32_t g_uni_last_cp;

static void uni_cb(void *user, uint32_t codepoint)
{
	ARG_UNUSED(user);
	g_uni_calls++;
	g_uni_last_cp = codepoint;
}

static void build_unicode(enum remappr_unicode_mode mode, bool with_cb)
{
	memset(uni_cells, 0, sizeof(uni_cells));
	uni_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_UNICODE,
						 .tap = CP_EACUTE};
	uni_km = (struct remappr_keymap){
		.cells = uni_cells,
		.num_layers = 1,
		.num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	g_uni_calls = 0;
	g_uni_last_cp = 0;
	eng_start(&uni_km);
	remappr_engine_set_unicode_mode(&g_eng, mode);
	if (with_cb) {
		remappr_engine_set_unicode_cb(&g_eng, uni_cb, NULL);
	}
}

/* Index of the first report at or after `from` in which `usage` is down, or
 * cap_count() when it never goes down again. Used to assert ORDER: a sequence is
 * only correct if its keys land in the right succession. */
static uint16_t first_down(uint8_t usage, uint16_t from)
{
	for (uint16_t i = from; i < cap_count(); i++) {
		if (cap_has_key(i, usage)) {
			return i;
		}
	}
	return cap_count();
}

/* Walk the four hex digits of U+00E9 in order from `from`, returning the index
 * just past the last one. `zero`/`nine` differ between the main row and the
 * keypad, which is exactly what the Windows mode changes. */
static uint16_t expect_hex_00e9(uint16_t from, uint8_t zero, uint8_t nine)
{
	uint16_t i = first_down(zero, from);

	zassert_true(i < cap_count(), "first hex digit '0' typed");
	/* The second '0' is the same usage, so it must go up and come back down:
	 * look for a report without it first, then for it down again. */
	uint16_t up = i;

	while (up < cap_count() && cap_has_key(up, zero)) {
		up++;
	}
	zassert_true(up < cap_count(), "the first '0' is released");

	uint16_t second = first_down(zero, up);

	zassert_true(second < cap_count(), "second hex digit '0' typed");

	uint16_t e_idx = first_down(U_E, second);

	zassert_true(e_idx < cap_count(), "third hex digit 'e' typed");

	uint16_t nine_idx = first_down(nine, e_idx);

	zassert_true(nine_idx < cap_count(), "fourth hex digit '9' typed");

	return (uint16_t)(nine_idx + 1U);
}

ZTEST(unicode, test_default_mode_types_nothing)
{
	build_unicode(REMAPPR_UNICODE_NONE, true);

	press(0, MS(0));
	release(0, MS(10));

	zassert_equal(g_uni_calls, 1, "the sink still fires");
	zassert_equal(g_uni_last_cp, CP_EACUTE, "with the codepoint");
	zassert_false(cap_key_ever(U_0), "no digits typed");
	zassert_false(cap_key_ever(U_U), "no 'u' typed");
}

ZTEST(unicode, test_linux_ibus_sequence)
{
	build_unicode(REMAPPR_UNICODE_LINUX, false);

	press(0, MS(0));

	uint16_t u_idx = first_down(U_U, 0);

	zassert_true(u_idx < cap_count(), "Ctrl+Shift+U is typed");
	zassert_equal(cap_mods(u_idx) & (MOD_LCTRL | MOD_LSHIFT),
		      MOD_LCTRL | MOD_LSHIFT,
		      "both modifiers are held on the 'u'");

	uint16_t after = expect_hex_00e9((uint16_t)(u_idx + 1U), U_0, U_9);

	zassert_true(first_down(U_ENTER, after) < cap_count(),
		     "Enter commits the sequence");

	release(0, MS(10));
	zassert_equal(cap_mods(cap_count() - 1), 0, "no modifier left held");
	zassert_equal(cap_last()[1], 0, "no key left held");
}

ZTEST(unicode, test_linux_releases_mods_before_the_digits)
{
	build_unicode(REMAPPR_UNICODE_LINUX, false);

	press(0, MS(0));

	/* IBUS reads a held Ctrl/Shift on the digits as a chord, so the hex must
	 * be typed with the modifiers already gone. */
	uint16_t d = first_down(U_0, first_down(U_U, 0) + 1U);

	zassert_true(d < cap_count(), "hex digit reached");
	zassert_equal(cap_mods(d) & (MOD_LCTRL | MOD_LSHIFT), 0,
		      "modifiers are released before the hex digits");
}

ZTEST(unicode, test_macos_holds_option_across_all_digits)
{
	build_unicode(REMAPPR_UNICODE_MACOS, false);

	press(0, MS(0));

	uint16_t first = first_down(U_0, 0);

	zassert_true(first < cap_count(), "hex typed");

	/* Option must stay down for every digit — that is what the Unicode Hex
	 * Input layout keys off. */
	for (uint16_t i = first; i < cap_count(); i++) {
		if (cap_has_key(i, U_0) || cap_has_key(i, U_E) ||
		    cap_has_key(i, U_9)) {
			zassert_equal(cap_mods(i) & MOD_LALT, MOD_LALT,
				      "Option held on every digit");
		}
	}

	(void)expect_hex_00e9(first, U_0, U_9);
	zassert_false(cap_key_ever(U_ENTER), "macOS needs no Enter");

	release(0, MS(10));
	zassert_equal(cap_mods(cap_count() - 1), 0, "Option is released");
}

ZTEST(unicode, test_windows_uses_the_keypad_digits)
{
	build_unicode(REMAPPR_UNICODE_WINDOWS, false);

	press(0, MS(0));

	uint16_t plus = first_down(U_KP_PLUS, 0);

	zassert_true(plus < cap_count(), "keypad '+' selects hex entry");
	zassert_equal(cap_mods(plus) & MOD_LALT, MOD_LALT, "Alt held on the '+'");

	/* Digits ride the KEYPAD here; a-f have no keypad key and stay main-row. */
	(void)expect_hex_00e9((uint16_t)(plus + 1U), U_KP_0, 0x61 /* KP 9 */);
	zassert_false(cap_key_ever(U_0), "main-row '0' is not used");

	release(0, MS(10));
	zassert_equal(cap_mods(cap_count() - 1), 0, "Alt is released");
}

ZTEST(unicode, test_wincompose_taps_compose_not_holds_it)
{
	build_unicode(REMAPPR_UNICODE_WINCOMPOSE, false);

	press(0, MS(0));

	uint16_t u_idx = first_down(U_U, 0);

	zassert_true(u_idx < cap_count(), "'u' follows the compose key");
	zassert_equal(cap_mods(u_idx) & MOD_RALT, 0,
		      "compose is tapped, not held across the sequence");
	zassert_true(cap_mods_ever(MOD_RALT), "compose (Right Alt) was tapped");

	uint16_t after = expect_hex_00e9((uint16_t)(u_idx + 1U), U_0, U_9);

	zassert_true(first_down(U_ENTER, after) < cap_count(), "Enter commits");
}

/* The player starts over for each codepoint, at its first step. */
ZTEST(unicode, test_a_second_codepoint_is_typed_in_full)
{
	uint16_t from = 0;

	build_unicode(REMAPPR_UNICODE_LINUX, false);

	for (int i = 0; i < 2; i++) {
		press(0, MS(20 * i));
		release(0, MS(20 * i + 10));

		uint16_t u_idx = first_down(U_U, from);

		zassert_true(u_idx < cap_count(), "Ctrl+Shift+U of codepoint %d", i);
		from = expect_hex_00e9((uint16_t)(u_idx + 1U), U_0, U_9);
		from = first_down(U_ENTER, from);
		zassert_true(from < cap_count(), "Enter of codepoint %d", i);
	}
}

ZTEST(unicode, test_mode_setter_rejects_an_unknown_method)
{
	build_unicode(REMAPPR_UNICODE_MACOS, false);

	remappr_engine_set_unicode_mode(&g_eng, (enum remappr_unicode_mode)200);
	zassert_equal(remappr_engine_unicode_mode(&g_eng), REMAPPR_UNICODE_MACOS,
		      "an unknown method leaves the selection untouched");
}

ZTEST_SUITE(unicode, NULL, NULL, NULL, NULL, NULL);
