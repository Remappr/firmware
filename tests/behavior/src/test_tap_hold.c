/*
 * Tap-hold flavor suite (§28): hold_preferred, balanced, tap_preferred,
 * tap_unless_interrupted, plus quick_tap, require_prior_idle, retro_tap and
 * hold_while_undecided.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* pos0 = the tap-hold under test; pos1 = plain B; pos2 = plain C. */
static struct remappr_behavior cells[3];
static struct remappr_keymap km;

static void build(uint8_t flavor, uint8_t flags, uint16_t qt, uint16_t ri)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP,
		.flavor = flavor,
		.flags = flags,
		.tap = U_A,
		.hold = REMAPPR_MOD_LSHIFT,
		.tapping_term_ms = 200,
		.quick_tap_ms = qt,
		.require_prior_idle_ms = ri,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* ---- hold_preferred ------------------------------------------------------- */

ZTEST(tap_hold, test_hold_preferred_tap)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	press(0, MS(0));
	release(0, MS(50)); /* released before term */

	zassert_true(cap_key_ever(U_A), "tap should emit A");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no shift on tap");
	zassert_equal(cap_last()[0], 0, "final modifiers cleared");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

ZTEST(tap_hold, test_hold_preferred_timeout_hold)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	press(0, MS(0));
	tick(MS(250)); /* term expired, held alone */

	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "shift held");
	zassert_false(cap_key_ever(U_A), "no tap emitted");
}

ZTEST(tap_hold, test_hold_preferred_interrupt_is_hold)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	press(0, MS(0));
	press(1, MS(50)); /* interrupt before term => hold immediately */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "shift asserted");
	zassert_true(cap_key_ever(U_B), "B emitted");
	/* B emitted while shift held. */
	bool shifted_b = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, U_B) &&
		    (cap_mods(i) & REMAPPR_MOD_LSHIFT)) {
			shifted_b = true;
		}
	}
	zassert_true(shifted_b, "B should be shifted");

	release(1, MS(80));
	release(0, MS(100));
	zassert_equal(cap_last()[0], 0, "all released");
}

/* ---- hold-trigger-on-release (§28 companion) ----------------------------- */

ZTEST(tap_hold, test_hold_on_release_defers_hold_to_interrupt_release)
{
	build(REMAPPR_TH_HOLD_PREFERRED,
	      REMAPPR_BHF_HOLD_TRIGGER_ON_RELEASE, 0, 0);
	press(0, MS(0));
	press(1, MS(50)); /* with the flag the hold is NOT decided on this press */
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT),
		      "hold must wait for the interrupt release");

	release(1, MS(80)); /* the interrupt key's release resolves the hold */
	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT),
		     "interrupt release => hold");
	zassert_true(cap_key_ever(U_B), "B emitted");

	release(0, MS(100));
	zassert_equal(cap_last()[0], 0, "all released");
}

ZTEST(tap_hold, test_hold_on_release_roll_is_tap)
{
	build(REMAPPR_TH_HOLD_PREFERRED,
	      REMAPPR_BHF_HOLD_TRIGGER_ON_RELEASE, 0, 0);
	press(0, MS(0));
	press(1, MS(50));
	release(0, MS(70)); /* own key up before the interrupt release => tap */
	release(1, MS(90));

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT),
		      "rolling off before the interrupt release taps");
	zassert_true(cap_key_ever(U_A), "A tapped");
	zassert_true(cap_key_ever(U_B), "B emitted");
}

/* ---- balanced ------------------------------------------------------------- */

ZTEST(tap_hold, test_balanced_completed_interrupt_is_hold)
{
	build(REMAPPR_TH_BALANCED, 0, 0, 0);
	press(0, MS(0));
	press(1, MS(50));
	release(1, MS(80)); /* other key pressed AND released => hold */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "hold decided");
	zassert_true(cap_key_ever(U_B), "B emitted");
}

ZTEST(tap_hold, test_balanced_own_release_first_is_tap)
{
	build(REMAPPR_TH_BALANCED, 0, 0, 0);
	press(0, MS(0));
	press(1, MS(50));
	release(0, MS(80)); /* our key up before interrupt key => tap */

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no hold");
	zassert_true(cap_key_ever(U_A), "A tapped");
	zassert_true(cap_key_ever(U_B), "B still emitted");
}

/* ---- tap_preferred -------------------------------------------------------- */

ZTEST(tap_hold, test_tap_preferred_interrupt_ignored)
{
	build(REMAPPR_TH_TAP_PREFERRED, 0, 0, 0);
	press(0, MS(0));
	press(1, MS(50));
	release(1, MS(70));
	release(0, MS(90)); /* released before term => tap despite interrupt */

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "interrupt ignored");
	zassert_true(cap_key_ever(U_A), "A tapped");
	zassert_true(cap_key_ever(U_B), "B emitted");
}

ZTEST(tap_hold, test_tap_preferred_timeout_hold)
{
	build(REMAPPR_TH_TAP_PREFERRED, 0, 0, 0);
	press(0, MS(0));
	press(1, MS(50));
	tick(MS(250)); /* only the term triggers a hold */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "term => hold");
	zassert_true(cap_key_ever(U_B), "captured B replayed");
}

/* ---- tap_unless_interrupted ---------------------------------------------- */

ZTEST(tap_hold, test_tap_unless_intr_held_alone_is_tap)
{
	build(REMAPPR_TH_TAP_UNLESS_INTR, 0, 0, 0);
	press(0, MS(0));
	tick(MS(250)); /* held alone past term => tap */

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no hold");
	zassert_true(cap_key_ever(U_A), "A tapped (still down)");

	release(0, MS(300));
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

ZTEST(tap_hold, test_tap_unless_intr_interrupt_is_hold)
{
	build(REMAPPR_TH_TAP_UNLESS_INTR, 0, 0, 0);
	press(0, MS(0));
	press(1, MS(50)); /* interrupted => hold */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "interrupt => hold");
	zassert_true(cap_key_ever(U_B), "B emitted");
}

/* ---- quick_tap ------------------------------------------------------------ */

ZTEST(tap_hold, test_quick_tap_repeats_as_tap)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 150, 0);
	/* First tap. */
	press(0, MS(0));
	release(0, MS(50));
	/* Re-press within quick_tap window => tap, even if held long. */
	press(0, MS(100));
	tick(MS(400));

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "quick_tap => no hold");
	zassert_true(cap_key_ever(U_A), "A held as tap");
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A still down (repeat)");
}

/* ---- require_prior_idle --------------------------------------------------- */

ZTEST(tap_hold, test_require_prior_idle_suppresses_hold)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 100);
	press(1, MS(0)); /* fast typing right before */
	release(1, MS(10));
	press(0, MS(50)); /* within prior-idle window => tap */
	tick(MS(300));

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "fast typing => tap");
	zassert_true(cap_key_ever(U_A), "A tapped");
}

ZTEST(tap_hold, test_require_prior_idle_allows_hold_when_idle)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 100);
	press(1, MS(0));
	release(1, MS(10));
	press(0, MS(200)); /* idle long enough => hold path available */
	tick(MS(500));

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "idle => hold allowed");
}

/* ---- retro_tap ------------------------------------------------------------ */

ZTEST(tap_hold, test_retro_tap_salvages_held_alone)
{
	build(REMAPPR_TH_HOLD_PREFERRED, REMAPPR_BHF_RETRO_TAP, 0, 0);
	press(0, MS(0));
	tick(MS(250));           /* hold decided (held alone) */
	release(0, MS(300));     /* no interrupt happened => tap on release */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "hold was active");
	zassert_true(cap_key_ever(U_A), "retro tap emitted A");
	zassert_equal(cap_last()[0], 0, "everything released");
}

ZTEST(tap_hold, test_no_retro_tap_without_flag)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	press(0, MS(0));
	tick(MS(250));
	release(0, MS(300));

	zassert_false(cap_key_ever(U_A), "no retro tap without flag");
}

/* ---- hold_while_undecided ------------------------------------------------- */

ZTEST(tap_hold, test_hold_while_undecided_sends_then_converts)
{
	build(REMAPPR_TH_HOLD_PREFERRED, REMAPPR_BHF_HOLD_WHILE_UNDECIDED, 0, 0);
	press(0, MS(0)); /* hold (shift) sent immediately */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "hold sent eagerly");

	release(0, MS(50)); /* resolves as tap => convert */
	zassert_true(cap_key_ever(U_A), "converted to tap A");
	zassert_equal(cap_last()[0], 0, "shift retracted on tap");
}

/* ---- next deadline (the run loop sleeps until it) ------------------------ */

ZTEST(tap_hold, test_next_deadline_follows_the_tapping_term)
{
	uint32_t dl = 0U;

	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	zassert_false(remappr_engine_next_deadline(&g_eng, MS(0), &dl),
		      "an idle engine has nothing armed");

	press(0, MS(10));
	zassert_true(remappr_engine_next_deadline(&g_eng, MS(20), &dl),
		     "an undecided tap-hold is armed");
	zassert_equal(dl, MS(210), "due at press + tapping term");

	tick(MS(250)); /* resolves as hold */
	zassert_false(remappr_engine_next_deadline(&g_eng, MS(250), &dl),
		      "a decided hold needs no wake");
	release(0, MS(300));
	zassert_false(remappr_engine_next_deadline(&g_eng, MS(300), &dl),
		      "released: idle again");
}

ZTEST(tap_hold, test_next_deadline_queued_event_is_due_now)
{
	uint32_t dl = 0U;
	struct remappr_key_event ev = {.position = 1, .pressed = true,
				       .time_us = MS(5)};

	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	(void)remappr_engine_post(&g_eng, &ev);
	zassert_true(remappr_engine_next_deadline(&g_eng, MS(7), &dl),
		     "a queued event needs a pump");
	zassert_equal(dl, MS(7), "due now");
	remappr_engine_pump(&g_eng, MS(7));
	zassert_false(remappr_engine_next_deadline(&g_eng, MS(7), &dl),
		      "drained and nothing armed");
}

ZTEST(tap_hold, test_next_deadline_picks_the_nearest)
{
	uint32_t dl = 0U;

	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	/* The tap-hold's term (due at 200 ms) and an event queued at 40 ms: the
	 * nearer one wins. */
	press(0, MS(0));
	struct remappr_key_event ev = {.position = 2, .pressed = true,
				       .time_us = MS(40)};

	(void)remappr_engine_post(&g_eng, &ev);
	zassert_true(remappr_engine_next_deadline(&g_eng, MS(40), &dl), NULL);
	zassert_equal(dl, MS(40), "the queued event comes before the term");
}

/* ---- the release debounce at the end of the term ---------------------------- */

static void build_debounced(void)
{
	build(REMAPPR_TH_HOLD_PREFERRED, 0, 0, 0);
	km.release_debounce_ms = 5;
}

ZTEST(tap_hold, test_release_in_debounce_at_the_term_is_a_tap)
{
	uint32_t dl = 0;

	build_debounced();
	press(0, MS(0));
	release(0, MS(197));
	zassert_true(remappr_engine_next_deadline(&g_eng, MS(197), &dl));
	zassert_equal(dl, MS(202), "the release decides, not the term");
	tick(MS(200));
	zassert_equal(cap_count(), 0U, "undecided at the term");
	zassert_true(remappr_engine_next_deadline(&g_eng, MS(200), &dl));
	zassert_equal(dl, MS(202), "no wake at the lapsed term");
	tick(MS(202));
	zassert_true(cap_key_ever(U_A), "a tap");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "never held");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

ZTEST(tap_hold, test_bounce_at_the_term_is_a_hold)
{
	uint32_t dl = 0;

	build_debounced();
	press(0, MS(0));
	release(0, MS(197));
	tick(MS(200));
	press(0, MS(201)); /* a bounce: the key never went up */
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "the lapsed term decides at once");
	zassert_false(remappr_engine_next_deadline(&g_eng, MS(201), &dl), "nothing left");
	zassert_false(cap_key_ever(U_A));
	release(0, MS(300));
	tick(MS(305));
	zassert_equal(cap_last()[0], 0, "released");
}

/* With the cluster's late slack the term is decided after it lapsed, so an edge
 * past the term can be in the debounce by then: that one held the key. */
ZTEST(tap_hold, test_release_after_the_term_is_a_hold)
{
	build_debounced();
	remappr_engine_set_late_us(&g_eng, 3000U);
	press(0, MS(0));
	release(0, MS(201));
	tick(MS(203));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "held");
	tick(MS(206));
	zassert_equal(cap_last()[0], 0, "released");
	zassert_false(cap_key_ever(U_A), "no tap");
}

/* ---- keys that were down before the tap-hold ------------------------------- */

ZTEST(tap_hold, test_earlier_key_goes_up_while_undecided)
{
	build(REMAPPR_TH_BALANCED, 0, 0, 0);
	press(1, MS(0));
	press(0, MS(10));
	release(1, MS(20));
	zassert_equal(cap_count(), 2U, "B down, B up");
	zassert_false(cap_has_key(1, U_B), "up at its release");
	press(1, MS(30)); /* again, now behind the decision */
	zassert_equal(cap_count(), 2U, "captured");
	release(0, MS(40));
	zassert_true(cap_has_key(2, U_A), "the tap comes first");
	zassert_true(cap_has_key(cap_count() - 1, U_B), "then B");
	release(1, MS(50));
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B up");
}

ZTEST(tap_hold, test_earlier_shift_still_covers_the_tap)
{
	build(REMAPPR_TH_BALANCED, 0, 0, 0);
	cells[1].tap = U_LSHIFT;
	press(1, MS(0));
	press(0, MS(10));
	release(1, MS(20));
	release(0, MS(30));
	for (uint16_t i = 0; i < cap_count(); i++) {
		zassert_true(!cap_has_key(i, U_A) || cap_mods(i) == REMAPPR_MOD_LSHIFT,
			     "a capital");
	}
	zassert_true(cap_key_ever(U_A));
	zassert_equal(cap_last()[0], 0, "Shift up after it");
}

ZTEST(tap_hold, test_earlier_layer_still_covers_a_captured_key)
{
	static struct remappr_behavior two_layers[6];

	build(REMAPPR_TH_BALANCED, 0, 0, 0);
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	memcpy(two_layers, cells, sizeof(cells));
	two_layers[3] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	two_layers[4] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	two_layers[5] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_D};
	km.cells = two_layers;
	km.num_layers = 2;
	press(1, MS(0));
	press(0, MS(10));
	press(2, MS(20)); /* pressed on layer 1 */
	release(1, MS(30));
	release(0, MS(40));
	zassert_true(cap_key_ever(U_D), "layer 1's key");
	zassert_false(cap_key_ever(U_C), "not layer 0's");
	release(2, MS(50));
	press(2, MS(60));
	zassert_true(cap_has_key(cap_count() - 1, U_C), "the layer is gone after it");
}

ZTEST_SUITE(tap_hold, NULL, NULL, NULL, NULL, NULL);
