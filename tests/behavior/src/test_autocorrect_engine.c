/*
 * Autocorrect engine glue (§5.2-E): the half lib/autocorrect deliberately does
 * not own — mapping emitted HID usages to dictionary characters, breaking the
 * typed run on a boundary key, and playing the correction (backspaces, then the
 * replacement) through the ordinary macro player.
 *
 * The matcher itself is covered by tests/autocorrect; here the assertions are
 * about what the HOST sees, so every case reads the captured report trace.
 *
 * With macro_default_wait_ms = 0 the player runs the whole sequence inside the
 * press, so these cases need no ticks.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_T         0x17
#define U_H         0x0B
#define U_SPACE     0x2C
#define U_BACKSPACE 0x2A

/*
 * "teh" -> "the", stored reversed ('h' -> 'e' -> 't'). Byte layout is spelled
 * out in tests/autocorrect; this is the same dictionary.
 */
static const uint8_t dict_teh[] = {
	0x00, 'h', 'e', 't', 0x00,             /* chain: h -> e -> t */
	0x81, 0x03, 0x03, 't', 'h', 'e', 0x00, /* match "the", no children */
};

static uint32_t g_now_ms;

/* Four positions: t, e, h, space — enough to type the typo and end the word. */
static struct remappr_behavior ac_cells[4];
static struct remappr_keymap ac_km;

static void build_autocorrect(bool enabled, const uint8_t *dict, size_t len)
{
	memset(ac_cells, 0, sizeof(ac_cells));
	ac_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_T};
	ac_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_E};
	ac_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_H};
	ac_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_SPACE};
	ac_km = (struct remappr_keymap){
		.cells = ac_cells,
		.num_layers = 1,
		.num_positions = 4,
		.default_tapping_term_ms = 200,
	};
	g_now_ms = 0;
	eng_start(&ac_km);
	remappr_engine_set_autocorrect_dict(&g_eng, dict, len);
	remappr_engine_set_autocorrect(&g_eng, enabled);
}

/* Tap a position on a monotonic clock — well inside the tapping term, so every
 * cell resolves as a plain tap and the trace is only about autocorrect. */

static void tap_pos(uint16_t pos)
{
	press(pos, MS(g_now_ms));
	g_now_ms += 10U;
	release(pos, MS(g_now_ms));
	g_now_ms += 10U;
}

/* Index of the first report at or after `from` with `usage` down. */
static uint16_t first_down(uint8_t usage, uint16_t from)
{
	for (uint16_t i = from; i < cap_count(); i++) {
		if (cap_has_key(i, usage)) {
			return i;
		}
	}
	return cap_count();
}

/* How many times `usage` transitions from up to down across the whole trace. */
static uint16_t count_taps(uint8_t usage)
{
	uint16_t taps = 0;
	bool down = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		bool now = cap_has_key(i, usage);

		if (now && !down) {
			taps++;
		}
		down = now;
	}
	return taps;
}

ZTEST(autocorrect_engine, test_typo_is_corrected)
{
	build_autocorrect(true, dict_teh, sizeof(dict_teh));

	tap_pos(0); /* t */
	tap_pos(1); /* e */
	tap_pos(2); /* h  -> completes "teh", fires the correction */

	/* Three backspaces delete the typo the host has already seen ... */
	zassert_equal(count_taps(U_BACKSPACE), 3, "one backspace per typed char");

	/* ... and "the" is typed after them, in order. */
	uint16_t bs = first_down(U_BACKSPACE, 0);
	uint16_t t_idx = first_down(U_T, bs);
	uint16_t h_idx = first_down(U_H, t_idx);
	uint16_t e_idx = first_down(U_E, h_idx);

	zassert_true(bs < cap_count(), "backspace emitted");
	zassert_true(t_idx < cap_count(), "'t' typed after the backspaces");
	zassert_true(h_idx < cap_count(), "'h' after 't'");
	zassert_true(e_idx < cap_count(), "'e' after 'h'");
}

/*
 * The typo's last key ('h') is still physically held when the correction plays,
 * and the replacement types 'h' again. The host only sees a new 'h' if the typo
 * 'h' went up first — so 'h' must go down twice in the trace, and the typo 'h'
 * must be on the wire on its own (released) before the first backspace.
 */
ZTEST(autocorrect_engine, test_replacement_retypes_the_held_typo_letter)
{
	build_autocorrect(true, dict_teh, sizeof(dict_teh));

	tap_pos(0); /* t */
	tap_pos(1); /* e */
	press(2, MS(g_now_ms)); /* h — completes "teh"; correction plays now */

	zassert_equal(count_taps(U_H), 2,
		      "typo 'h' and replacement 'h' are two distinct key-downs");

	uint16_t h_typo = first_down(U_H, 0);
	uint16_t bs = first_down(U_BACKSPACE, 0);

	zassert_true(h_typo < bs, "the typo 'h' reaches the host first");
	zassert_false(cap_has_key(bs, U_H),
		      "and is released before the first backspace");

	release(2, MS(g_now_ms + 10U));
	zassert_false(cap_has_key(cap_count() - 1, U_H), "nothing left held");
}

ZTEST(autocorrect_engine, test_disabled_flag_types_nothing_extra)
{
	build_autocorrect(false, dict_teh, sizeof(dict_teh));

	tap_pos(0);
	tap_pos(1);
	tap_pos(2);

	zassert_equal(count_taps(U_BACKSPACE), 0,
		      "the flag is off: the typo stands");
}

ZTEST(autocorrect_engine, test_no_dictionary_types_nothing_extra)
{
	build_autocorrect(true, NULL, 0);

	tap_pos(0);
	tap_pos(1);
	tap_pos(2);

	zassert_equal(count_taps(U_BACKSPACE), 0, "nothing to match against");
}

ZTEST(autocorrect_engine, test_word_boundary_breaks_the_run)
{
	build_autocorrect(true, dict_teh, sizeof(dict_teh));

	tap_pos(0); /* t */
	tap_pos(1); /* e */
	tap_pos(3); /* space: the run ends here */
	tap_pos(2); /* h — must NOT complete "teh" across the space */

	zassert_equal(count_taps(U_BACKSPACE), 0,
		      "a boundary key must not be typed through");
}

ZTEST(autocorrect_engine, test_correction_runs_once_per_typo)
{
	build_autocorrect(true, dict_teh, sizeof(dict_teh));

	tap_pos(0);
	tap_pos(1);
	tap_pos(2); /* fires */
	tap_pos(2); /* another 'h' must not re-fire off the rewritten text */

	zassert_equal(count_taps(U_BACKSPACE), 3,
		      "history is cleared by the correction");
}

/* The player starts over for each correction, at its first step. */
ZTEST(autocorrect_engine, test_a_second_typo_is_corrected_too)
{
	build_autocorrect(true, dict_teh, sizeof(dict_teh));

	for (int word = 1; word <= 2; word++) {
		tap_pos(0);
		tap_pos(1);
		tap_pos(2); /* fires */
		zassert_equal(count_taps(U_BACKSPACE), 3 * word, "typo %d is deleted", word);
		zassert_equal(count_taps(U_T), 2 * word, "and typed again, right");
		tap_pos(3); /* space */
	}
}

ZTEST(autocorrect_engine, test_invalid_dictionary_is_refused)
{
	/* Offset past the end: bind must fall back to "no dictionary" rather
	 * than leaving the engine matching against a broken structure. */
	static const uint8_t bad[] = {0x01, 'h', 0xFF, 0x00, 0x00};

	build_autocorrect(true, bad, sizeof(bad));

	tap_pos(0);
	tap_pos(1);
	tap_pos(2);

	zassert_equal(count_taps(U_BACKSPACE), 0, "invalid dictionary is inert");
}

ZTEST_SUITE(autocorrect_engine, NULL, NULL, NULL, NULL, NULL);
