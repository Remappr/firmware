/*
 * Auto mouse-layer + dynamic-macro suite (§5.2-B / §5.2-D). &autolayer toggles a
 * pointer-activity layer that remappr_engine_pointer_active() pushes and tick
 * pops after idle; &recordmacro / &playmacro capture and replay a keystroke slot.
 * (&dragscroll is mouse-op sugar — covered by the keymap_parse suite + the mouse
 * callback path.)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* ---- &autolayer (§5.2-B) ------------------------------------------------- */

/* L0: pos0 = autolayer(L1), pos1 = A. L1: pos1 = B (pos0 transparent). */
static struct remappr_behavior al_cells[2 * 2];
static struct remappr_keymap al_km;

static void build_autolayer(void)
{
	memset(al_cells, 0, sizeof(al_cells));
	al_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_AUTO_LAYER,
						.hold = 1};
	al_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	al_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	al_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	al_km = (struct remappr_keymap){
		.cells = al_cells, .num_layers = 2, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&al_km);
}

ZTEST(pointer_macro, test_autolayer_activates_on_pointer)
{
	build_autolayer();

	press(0, MS(0)); /* enable the auto mouse-layer (target L1) */
	release(0, MS(5));
	press(1, MS(10)); /* no pointer activity yet -> base A */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "base before activity");
	release(1, MS(15));

	remappr_engine_pointer_active(&g_eng, MS(20), 0); /* pointer moves -> push L1 */
	press(1, MS(25));
	zassert_true(cap_has_key(cap_count() - 1, U_B), "auto-layer active -> B");
	release(1, MS(30));

	tick(MS(521)); /* idle past 500ms (20 + 500) -> pop */
	press(1, MS(530));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "popped after idle -> A");
	release(1, MS(535));
}

ZTEST(pointer_macro, test_autolayer_toggle_off)
{
	build_autolayer();

	press(0, MS(0)); /* on */
	release(0, MS(5));
	remappr_engine_pointer_active(&g_eng, MS(10), 0); /* push L1 */
	press(0, MS(20)); /* pos0 falls through L1 -> autolayer: toggle off + pop */
	release(0, MS(25));
	press(1, MS(30));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "toggled off -> base A");
	release(1, MS(35));
}

/* ---- &recordmacro / &playmacro (§5.2-D) ---------------------------------- */

/* pos0 = recordmacro slot 0, pos1 = A, pos2 = B, pos3 = playmacro slot 0. */
static struct remappr_behavior dm_cells[4];
static struct remappr_keymap dm_km;

static void build_dynmacro(void)
{
	memset(dm_cells, 0, sizeof(dm_cells));
	dm_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MACRO_RECORD,
						.tap = 0};
	dm_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	dm_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	dm_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_MACRO_PLAY,
						.tap = 0};
	dm_km = (struct remappr_keymap){
		.cells = dm_cells, .num_layers = 1, .num_positions = 4,
		.default_tapping_term_ms = 200,
	};
	eng_start(&dm_km);
}

ZTEST(pointer_macro, test_dynamic_macro_record_replay)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	build_dynmacro();

	press(0, MS(0)); /* start recording slot 0 */
	release(0, MS(5));
	press(1, MS(10)); /* A captured */
	release(1, MS(15));
	press(2, MS(20)); /* B captured */
	release(2, MS(25));
	press(0, MS(30)); /* stop recording */
	release(0, MS(35));
#if REMAPPR_BEHAVIOR_HAS_MACROS
	zassert_equal(g_eng.dyn_len[0], 2, "recorded two keystrokes");
#endif

	uint16_t before = cap_count();

	press(3, MS(40)); /* play slot 0 -> replays A then B */
	release(3, MS(45));

	bool a_after = false, b_after = false;

	for (uint16_t i = before; i < cap_count(); i++) {
		if (cap_has_key(i, U_A)) {
			a_after = true;
		}
		if (cap_has_key(i, U_B)) {
			b_after = true;
		}
	}
	zassert_true(a_after, "replay emits A");
	zassert_true(b_after, "replay emits B");
	zassert_equal(cap_last()[0], 0, "settles clean after replay");
}

ZTEST_SUITE(pointer_macro, NULL, NULL, NULL, NULL, NULL);
