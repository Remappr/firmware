/*
 * Macro suite (§43.5): REMAPPR_BH_MACRO plays keymap->macros[`tap`] on press.
 * PRESS/RELEASE hold or drop a usage, TAP does both (a discrete keystroke), WAIT
 * pauses playback until a later tick. Covers Ctrl+C (mod held across an inner
 * tap), multi-key text, timed playback across a WAIT, no stranded output, and
 * config-flush mid-WAIT releasing what the macro still holds, and CALL steps
 * (nested play, release at the outermost end, run-time skips).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[1];
static struct remappr_macro macros[1];
static struct remappr_keymap km;

static void build(const struct remappr_macro_step *steps, uint16_t n)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MACRO, .tap = 0};
	macros[0] = (struct remappr_macro){.steps = steps, .num_steps = n};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 1,
		.macros = macros,
		.num_macros = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* Did any single report have both `mods` asserted and `usage` down? */
static bool cap_key_with_mods(uint8_t usage, uint8_t mods)
{
	for (uint16_t i = 0; i < cap_count(); i++) {
		if ((cap_mods(i) & mods) == mods && cap_has_key(i, usage)) {
			return true;
		}
	}
	return false;
}

ZTEST(macro, test_ctrl_c_holds_mod_across_inner_tap)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_PRESS, U_LCTRL},
		{REMAPPR_MACRO_TAP, U_C},
		{REMAPPR_MACRO_RELEASE, U_LCTRL},
	};
	build(steps, 3);

	press(0, MS(0)); /* fire-and-forget: macro plays to completion now */

	zassert_true(cap_key_ever(U_C), "C tapped");
	zassert_true(cap_mods_ever(REMAPPR_MOD_LCTRL), "Ctrl asserted");
	zassert_true(cap_key_with_mods(U_C, REMAPPR_MOD_LCTRL),
		     "C must be down while Ctrl is held");
	/* Nothing stranded once the macro ends. */
	zassert_equal(cap_last()[0], 0, "no mods left held");
	zassert_false(cap_has_key(cap_count() - 1, U_C), "no key left held");
}

ZTEST(macro, test_text_taps_each_key)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_TAP, U_A},
		{REMAPPR_MACRO_TAP, U_B},
		{REMAPPR_MACRO_TAP, U_C},
	};
	build(steps, 3);

	press(0, MS(0));

	zassert_true(cap_key_ever(U_A), "A");
	zassert_true(cap_key_ever(U_B), "B");
	zassert_true(cap_key_ever(U_C), "C");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_wait_defers_later_steps)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_TAP, U_A},
		{REMAPPR_MACRO_WAIT, 100}, /* ms */
		{REMAPPR_MACRO_TAP, U_B},
	};
	build(steps, 3);

	press(0, MS(0)); /* runs up to the WAIT */
	zassert_true(cap_key_ever(U_A), "A fired before the wait");
	zassert_false(cap_key_ever(U_B), "B blocked behind the wait");

	tick(MS(50)); /* not due yet */
	zassert_false(cap_key_ever(U_B), "still waiting at 50ms");

	tick(MS(100)); /* wait elapses => B taps */
	zassert_true(cap_key_ever(U_B), "B fires once the wait is due");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_default_wait_gaps_steps)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_TAP, U_A},
		{REMAPPR_MACRO_TAP, U_B},
	};
	build(steps, 2);
	km.macro_default_wait_ms = 100; /* implicit gap between steps */
	eng_start(&km);

	press(0, MS(0));
	zassert_true(cap_key_ever(U_A), "A fired");
	zassert_false(cap_key_ever(U_B), "B blocked behind the default gap");

	tick(MS(50));
	zassert_false(cap_key_ever(U_B), "still gapped at 50ms");

	tick(MS(100)); /* gap elapses => B taps */
	zassert_true(cap_key_ever(U_B), "B fires once the gap is due");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_default_tap_holds_key)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_TAP, U_A},
	};
	build(steps, 1);
	km.macro_default_tap_ms = 80; /* hold each tap this long */
	eng_start(&km);

	press(0, MS(0));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A held down");

	tick(MS(40));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A still held at 40ms");

	tick(MS(80)); /* tap duration elapses => A releases */
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released after tap");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_default_tap_then_gap)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_TAP, U_A},
		{REMAPPR_MACRO_TAP, U_B},
	};
	build(steps, 2);
	km.macro_default_tap_ms = 50;
	km.macro_default_wait_ms = 50;
	eng_start(&km);

	press(0, MS(0)); /* A down, release deferred 50ms */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A held");
	zassert_false(cap_key_ever(U_B), "B not yet");

	tick(MS(50)); /* A releases, then the 50ms gap before B */
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
	zassert_false(cap_key_ever(U_B), "B still behind the gap");

	tick(MS(100)); /* gap elapses => B taps (also held 50ms) */
	zassert_true(cap_has_key(cap_count() - 1, U_B), "B down");

	tick(MS(150)); /* B releases */
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B released");
	zassert_equal(cap_last()[0], 0, "clean");
}

ZTEST(macro, test_config_flush_releases_held_during_wait)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_PRESS, U_LSHIFT},
		{REMAPPR_MACRO_WAIT, 100},
		{REMAPPR_MACRO_RELEASE, U_LSHIFT},
	};
	static struct remappr_behavior cells2[1];
	static struct remappr_keymap km2;

	build(steps, 3);

	press(0, MS(0)); /* Shift down, then paused on the WAIT */
	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "Shift held during wait");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "still held mid-wait");

	/* Swap the keymap mid-macro: the flush must drop the held Shift. */
	cells2[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	km2 = (struct remappr_keymap){
		.cells = cells2, .num_layers = 1, .num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	remappr_engine_set_keymap(&g_eng, &km2);

	zassert_equal(cap_last()[0], 0, "config flush released the macro's Shift");
}

ZTEST(macro, test_pause_for_release_waits_for_key_up)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_PRESS, U_A},
		{REMAPPR_MACRO_PAUSE_FOR_RELEASE, 0},
		{REMAPPR_MACRO_RELEASE, U_A},
		{REMAPPR_MACRO_TAP, U_B},
	};
	build(steps, 4);

	press(0, MS(0)); /* A down, playback parks on the pause */
	zassert_true(cap_key_ever(U_A), "A pressed before the pause");
	zassert_false(cap_key_ever(U_B), "B blocked while the key is held");
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A still held");

	tick(MS(500)); /* time alone must NOT resume a release-pause */
	zassert_false(cap_key_ever(U_B), "still paused after 500ms held");

	release(0, MS(600)); /* key up => remaining steps run */
	zassert_true(cap_key_ever(U_B), "B fires once the key releases");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_pause_for_release_noop_when_already_released)
{
	static const struct remappr_macro_step steps[] = {
		{REMAPPR_MACRO_WAIT, 100},
		{REMAPPR_MACRO_PAUSE_FOR_RELEASE, 0},
		{REMAPPR_MACRO_TAP, U_B},
	};
	build(steps, 3);

	press(0, MS(0));    /* parks on the WAIT */
	release(0, MS(10)); /* invoker lifts BEFORE the pause step runs */
	zassert_false(cap_key_ever(U_B), "still behind the wait");

	tick(MS(150)); /* wait elapses; the pause is a no-op (key already up) */
	zassert_true(cap_key_ever(U_B), "pause ran through: invoker already up");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

#if REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0
/* ---- CALL steps: a macro plays another keymap macro inline ---------------- */

static struct remappr_macro call_macros[2];

/* Cell 0 plays macro 0 (@p a); macro 1 is @p b. */
static void build_calls(const struct remappr_macro_step *a, uint16_t na,
			const struct remappr_macro_step *b, uint16_t nb)
{
	build(a, na);
	call_macros[0] = (struct remappr_macro){.steps = a, .num_steps = na};
	call_macros[1] = (struct remappr_macro){.steps = b, .num_steps = nb};
	km.macros = call_macros;
	km.num_macros = 2;
	eng_start(&km);
}

/* The first report with @p usage down (UINT16_MAX: none). */
static uint16_t first_with(uint8_t usage)
{
	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, usage)) {
			return i;
		}
	}
	return UINT16_MAX;
}

/* How many times @p usage went down. */
static uint16_t presses_of(uint8_t usage)
{
	uint16_t n = 0;

	for (uint16_t i = 0; i < cap_count(); i++) {
		n += (cap_has_key(i, usage) && (i == 0 || !cap_has_key(i - 1, usage))) ? 1 : 0;
	}
	return n;
}

ZTEST(macro, test_call_plays_inline)
{
	static const struct remappr_macro_step a[] = {
		{REMAPPR_MACRO_TAP, U_A}, {REMAPPR_MACRO_CALL, 1}, {REMAPPR_MACRO_TAP, U_C},
	};
	static const struct remappr_macro_step b[] = {{REMAPPR_MACRO_TAP, U_B}};

	build_calls(a, ARRAY_SIZE(a), b, ARRAY_SIZE(b));
	press(0, MS(0));

	zassert_true(first_with(U_A) < first_with(U_B), "A before the called B");
	zassert_true(first_with(U_B) < first_with(U_C), "the caller goes on after B");
	zassert_not_equal(first_with(U_C), UINT16_MAX, "C played");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_call_releases_only_at_the_outermost_end)
{
	/* B presses Shift and ends without releasing it: the caller's C must
	 * still be shifted, and Shift drops once the outer macro ends. */
	static const struct remappr_macro_step a[] = {
		{REMAPPR_MACRO_CALL, 1}, {REMAPPR_MACRO_TAP, U_C},
	};
	static const struct remappr_macro_step b[] = {{REMAPPR_MACRO_PRESS, U_LSHIFT}};

	build_calls(a, ARRAY_SIZE(a), b, ARRAY_SIZE(b));
	press(0, MS(0));

	zassert_true(cap_key_with_mods(U_C, REMAPPR_MOD_LSHIFT), "Shift kept past B's end");
	zassert_equal(cap_last()[0], 0, "the outer end released Shift");
	zassert_false(cap_has_key(cap_count() - 1, U_C), "no key left held");
}

ZTEST(macro, test_call_default_gap_spans_the_return)
{
	static const struct remappr_macro_step a[] = {
		{REMAPPR_MACRO_CALL, 1}, {REMAPPR_MACRO_TAP, U_C},
	};
	static const struct remappr_macro_step b[] = {{REMAPPR_MACRO_TAP, U_B}};

	build_calls(a, ARRAY_SIZE(a), b, ARRAY_SIZE(b));
	km.macro_default_wait_ms = 100;
	eng_start(&km);

	press(0, MS(0));
	zassert_not_equal(first_with(U_B), UINT16_MAX, "B played");
	zassert_equal(first_with(U_C), UINT16_MAX, "C waits out the gap after B");

	tick(MS(100));
	zassert_not_equal(first_with(U_C), UINT16_MAX, "C after the gap");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(macro, test_call_past_the_last_macro_is_skipped)
{
	static const struct remappr_macro_step a[] = {
		{REMAPPR_MACRO_CALL, 9}, {REMAPPR_MACRO_TAP, U_C},
	};
	static const struct remappr_macro_step b[] = {{REMAPPR_MACRO_TAP, U_B}};

	build_calls(a, ARRAY_SIZE(a), b, ARRAY_SIZE(b));
	press(0, MS(0));

	zassert_equal(first_with(U_B), UINT16_MAX, "nothing called");
	zassert_not_equal(first_with(U_C), UINT16_MAX, "the macro went on");
}

ZTEST(macro, test_call_past_the_depth_is_skipped)
{
	/* A calls itself: it plays once per level (the outer one plus DEPTH
	 * nested), then the call past the limit is skipped and all return. */
	static const struct remappr_macro_step a[] = {
		{REMAPPR_MACRO_CALL, 0}, {REMAPPR_MACRO_TAP, U_A},
	};
	static const struct remappr_macro_step b[] = {{REMAPPR_MACRO_TAP, U_B}};

	build_calls(a, ARRAY_SIZE(a), b, ARRAY_SIZE(b));
	press(0, MS(0));

	zassert_equal(presses_of(U_A), REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH + 1,
		      "one A per level");
	zassert_equal(cap_last()[0], 0, "settles clean");
}
#endif

ZTEST_SUITE(macro, NULL, NULL, NULL, NULL, NULL);
