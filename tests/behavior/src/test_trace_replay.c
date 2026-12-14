/*
 * Trace-replay suite (§35): feed recorded event streams and assert byte-exact
 * NKRO report sequences. Reports are deduplicated by the harness, so each entry
 * is a real settled state change.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* Build an expected NKRO report: modifier byte + one optional key. */
static void mk(uint8_t *out, uint8_t mods, uint8_t usage)
{
	memset(out, 0, REMAPPR_KBD_NKRO_LEN);
	out[0] = mods;
	if (usage != 0) {
		out[1 + (usage >> 3)] |= (uint8_t)(1U << (usage & 0x7));
	}
}

static void assert_report(uint16_t i, uint8_t mods, uint8_t usage)
{
	uint8_t exp[REMAPPR_KBD_NKRO_LEN];

	mk(exp, mods, usage);
	zassert_mem_equal(g_cap.reports[i], exp, REMAPPR_KBD_NKRO_LEN,
			  "report %u mismatch", i);
}

/* pos1 = A, pos2 = B, pos0 = home-row mod-tap (tap=C, hold=LCTRL). */
static struct remappr_behavior cells[3];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP,
		.flavor = REMAPPR_TH_HOLD_PREFERRED,
		.tap = U_C,
		.hold = REMAPPR_MOD_LCTRL,
		.tapping_term_ms = 200,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* Typing "ab": clean make/break pairs, exact 4-report sequence. */
ZTEST(trace, test_type_ab)
{
	build();
	press(1, MS(0));
	release(1, MS(20));
	press(2, MS(40));
	release(2, MS(60));

	zassert_equal(cap_count(), 4, "expected 4 settled reports");
	assert_report(0, 0, U_A);
	assert_report(1, 0, 0);
	assert_report(2, 0, U_B);
	assert_report(3, 0, 0);
}

/* Ctrl chord via mod-tap hold: hold pos0 past term, tap A, release. */
ZTEST(trace, test_ctrl_chord)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build();
	press(0, MS(0));
	tick(MS(250));       /* hold resolves => LCTRL */
	press(1, MS(260));   /* A while ctrl held */
	release(1, MS(280));
	release(0, MS(300)); /* ctrl up */

	zassert_equal(cap_count(), 4, "expected 4 settled reports");
	assert_report(0, REMAPPR_MOD_LCTRL, 0);          /* ctrl down */
	assert_report(1, REMAPPR_MOD_LCTRL, U_A);        /* ctrl + A    */
	assert_report(2, REMAPPR_MOD_LCTRL, 0);          /* A up        */
	assert_report(3, 0, 0);                          /* ctrl up     */
}

ZTEST_SUITE(trace, NULL, NULL, NULL, NULL, NULL);
