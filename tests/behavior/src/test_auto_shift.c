/*
 * Auto-shift suite (§43.5 Track B): a per-key tap-hold whose hold output is the
 * shifted form (mods+usage). A quick tap types the plain usage; holding past the
 * tapping term types mods+usage. Paired with flavor TAP_PREFERRED so interrupts
 * (fast typing) never shift — only the term decides.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* pos0 = the auto-shift key (A); pos1 = plain B. */
static struct remappr_behavior cells[2];
static struct remappr_keymap km;

static void build(uint8_t flavor, uint8_t flags, uint16_t hold_mods)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_AUTO_SHIFT,
		.flavor = flavor,
		.flags = flags,
		.tap = U_A,
		.hold = hold_mods,
		.tapping_term_ms = 200,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* ---- quick tap = unshifted ----------------------------------------------- */

ZTEST(auto_shift, test_quick_tap_is_unshifted)
{
	build(REMAPPR_TH_TAP_PREFERRED, 0, REMAPPR_MOD_LSHIFT);
	press(0, MS(0));
	release(0, MS(50)); /* released before term */

	zassert_true(cap_key_ever(U_A), "tap should emit A");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no shift on a quick tap");
	zassert_equal(cap_last()[0], 0, "final modifiers cleared");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

/* ---- hold past term = shifted -------------------------------------------- */

ZTEST(auto_shift, test_hold_emits_shifted)
{
	build(REMAPPR_TH_TAP_PREFERRED, 0, REMAPPR_MOD_LSHIFT);
	press(0, MS(0));
	tick(MS(250)); /* term expired, held alone => shifted */

	zassert_true(cap_key_ever(U_A), "A emitted on hold");
	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "shift asserted on hold");

	/* Every report that shows A down must also show shift — the shifted form
	 * is emitted atomically (no unshifted-A frame). */
	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, U_A)) {
			zassert_true((cap_mods(i) & REMAPPR_MOD_LSHIFT) != 0,
				     "A must never be down without shift");
		}
	}

	release(0, MS(300));
	zassert_equal(cap_last()[0], 0, "shift cleared on release");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

/* ---- tap_preferred: interrupt never shifts (fast typing) ----------------- */

ZTEST(auto_shift, test_fast_typing_stays_unshifted)
{
	build(REMAPPR_TH_TAP_PREFERRED, 0, REMAPPR_MOD_LSHIFT);
	press(0, MS(0));
	press(1, MS(50));   /* interrupt before term */
	release(1, MS(70));
	release(0, MS(90)); /* our key up before term => tap despite interrupt */

	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "interrupt must not shift");
	zassert_true(cap_key_ever(U_A), "A tapped");
	zassert_true(cap_key_ever(U_B), "B emitted");
}

/* ---- the hold mod mask is configurable ----------------------------------- */

ZTEST(auto_shift, test_custom_hold_mod)
{
	build(REMAPPR_TH_TAP_PREFERRED, 0, REMAPPR_MOD_LCTRL);
	press(0, MS(0));
	tick(MS(250)); /* hold => ctrl+A, not shift+A */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LCTRL), "ctrl asserted on hold");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "no shift for a ctrl mask");
	zassert_true(cap_key_ever(U_A), "A emitted");

	release(0, MS(300));
	zassert_equal(cap_last()[0], 0, "ctrl cleared on release");
}

/* ---- hold_while_undecided: eager shift retracts if it resolves as a tap --- */

ZTEST(auto_shift, test_eager_hold_converts_to_tap)
{
	build(REMAPPR_TH_TAP_PREFERRED, REMAPPR_BHF_HOLD_WHILE_UNDECIDED,
	      REMAPPR_MOD_LSHIFT);
	press(0, MS(0)); /* shift+A sent eagerly */

	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT), "eager shift sent");

	release(0, MS(50)); /* before term => convert to a plain tap */
	zassert_true(cap_key_ever(U_A), "A emitted");
	zassert_equal(cap_last()[0], 0, "shift retracted on tap");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

ZTEST_SUITE(auto_shift, NULL, NULL, NULL, NULL, NULL);
