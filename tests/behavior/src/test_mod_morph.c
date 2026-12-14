/*
 * Mod-morph suite (§43.3): REMAPPR_BH_MOD_MORPH picks a sub-behavior by the
 * held modifier mask. Exercises the §43.3 sub-behavior invocation primitive —
 * the unmorphed/morphed branches, optional trigger-mod suppression, and release
 * cleanup. Powers grave-escape / space-cadet style keys.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/*
 * pos0 = mod-morph (shift => B, else A); pos1 = a real LSHIFT key; pos2 = C.
 */
static struct remappr_behavior cells[3];
static struct remappr_behavior subs[2];
static struct remappr_keymap km;

static void build(uint8_t flags)
{
	memset(cells, 0, sizeof(cells));
	memset(subs, 0, sizeof(subs));

	subs[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	subs[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_MORPH,
		.flags = flags,
		.hold = REMAPPR_MOD_LSHIFT, /* trigger mask */
		.sub_index = 0,
		.sub_count = 2,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY,
					     .tap = U_LSHIFT};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 3,
		.subs = subs,
		.num_subs = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* ---- unmorphed branch ----------------------------------------------------- */

ZTEST(mod_morph, test_default_branch_no_mods)
{
	build(0);
	press(0, MS(0));
	release(0, MS(20));

	zassert_true(cap_key_ever(U_A), "no mod held => unmorphed sub A");
	zassert_false(cap_key_ever(U_B), "morphed sub B must not fire");
	zassert_equal(cap_last()[0], 0, "no residual modifiers");
}

/* ---- morphed branch (mods kept) ------------------------------------------- */

ZTEST(mod_morph, test_morphed_branch_keeps_mods)
{
	build(0);
	press(1, MS(0));  /* hold LSHIFT */
	press(0, MS(10)); /* morph key while shift held */

	/* Some captured report has B down AND shift still asserted. */
	bool b_with_shift = false;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, U_B) &&
		    (cap_mods(i) & REMAPPR_MOD_LSHIFT)) {
			b_with_shift = true;
		}
	}
	zassert_true(b_with_shift, "shift held => morphed sub B with shift kept");
	zassert_false(cap_key_ever(U_A), "unmorphed sub A must not fire");

	release(0, MS(20));
	release(1, MS(30));
	zassert_equal(cap_last()[0], 0, "all mods released");
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B released");
}

/* ---- morphed branch with trigger-mod suppression -------------------------- */

ZTEST(mod_morph, test_morphed_branch_suppresses_mods)
{
	build(REMAPPR_BHF_MORPH_SUPPRESS_MODS);
	press(1, MS(0));  /* hold LSHIFT */
	press(0, MS(10)); /* morph key: B emitted WITHOUT shift */

	/* The settled report with B down must carry no shift. */
	uint16_t last = cap_count() - 1;

	zassert_true(cap_has_key(last, U_B), "morphed sub B emitted");
	zassert_equal(cap_mods(last), 0, "trigger shift suppressed while morphed");

	/* Releasing the morph key restores the still-held shift. */
	release(0, MS(20));
	zassert_true(cap_mods(cap_count() - 1) & REMAPPR_MOD_LSHIFT,
		     "shift reappears after morph key releases");
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B released");

	release(1, MS(30));
	zassert_equal(cap_last()[0], 0, "shift released");
}

/* ---- ANY-mod trigger (grave-escape shape) ---------------------------------- */

/* Rebuild with a two-mod trigger (LSHIFT|LCTRL) and pos1 holding only LSHIFT:
 * ALL-semantics must NOT morph on the partial mask; ANY-semantics must. */
static void build_two_mod(uint8_t flags, uint16_t suppress)
{
	build(flags);
	cells[0].hold = REMAPPR_MOD_LSHIFT | REMAPPR_MOD_LCTRL;
	cells[0].tap = suppress;
	eng_start(&km);
}

ZTEST(mod_morph, test_partial_trigger_all_semantics_no_morph)
{
	build_two_mod(0, 0);
	press(1, MS(0));  /* LSHIFT only — half the trigger mask */
	press(0, MS(10));
	release(0, MS(20));
	release(1, MS(30));

	zassert_true(cap_key_ever(U_A), "half the mask (ALL mode) => unmorphed");
	zassert_false(cap_key_ever(U_B), "morphed sub must not fire");
}

ZTEST(mod_morph, test_partial_trigger_any_semantics_morphs)
{
	build_two_mod(REMAPPR_BHF_MORPH_ANY_MOD, 0);
	press(1, MS(0));  /* LSHIFT only — enough under ANY */
	press(0, MS(10));
	release(0, MS(20));
	release(1, MS(30));

	zassert_true(cap_key_ever(U_B), "any trigger mod held => morphed sub B");
	zassert_false(cap_key_ever(U_A), "unmorphed sub must not fire");
}

/* ---- explicit suppress mask (keep-mods) ------------------------------------ */

ZTEST(mod_morph, test_explicit_suppress_mask_keeps_other_mods)
{
	/* Trigger = LSHIFT|LCTRL under ANY; suppress ONLY LSHIFT (`tap` mask) so
	 * a held Ctrl survives into the morphed report (keep-mods). pos1 holds
	 * LSHIFT; morph fires and the report must drop shift but keep... use a
	 * second scenario: hold LSHIFT, suppress mask = LCTRL — shift is NOT in
	 * the suppress mask, so it stays visible while morphed. */
	build_two_mod(REMAPPR_BHF_MORPH_ANY_MOD | REMAPPR_BHF_MORPH_SUPPRESS_MODS,
		      REMAPPR_MOD_LCTRL);
	press(1, MS(0));  /* hold LSHIFT */
	press(0, MS(10)); /* morphs; suppress mask names only LCTRL */

	uint16_t last = cap_count() - 1;

	zassert_true(cap_has_key(last, U_B), "morphed sub B emitted");
	zassert_true((cap_mods(last) & REMAPPR_MOD_LSHIFT) != 0,
		     "shift kept: it is outside the explicit suppress mask");

	release(0, MS(20));
	release(1, MS(30));
	zassert_equal(cap_last()[0], 0, "settles clean");
}

/* ---- partial mask does not morph ------------------------------------------ */

ZTEST(mod_morph, test_other_mod_does_not_trigger)
{
	build(0);
	/* pos2 is C, not a modifier — holding it must not morph. */
	press(2, MS(0));
	press(0, MS(10));
	release(0, MS(20));
	release(2, MS(30));

	zassert_true(cap_key_ever(U_A), "non-trigger key held => still unmorphed");
	zassert_false(cap_key_ever(U_B), "morphed sub must not fire");
}

ZTEST_SUITE(mod_morph, NULL, NULL, NULL, NULL, NULL);
