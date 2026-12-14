/*
 * Device-lock + term-tuning suite (§5.2-I / §5.2-C). &guilock masks the GUI
 * modifiers out of the report; &secure swallows all key input until unlocked;
 * &tunetapterm overrides the engine's tap/hold term at runtime. (The device-verb
 * sugar &nkro/&extpower/&cleareeprom/&debug/&swapkeys lower to BH_SYSTEM and are
 * covered by the keymap_parse suite + the existing system callback path.)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_LGUI 0xE3
#define U_J    0x0D

enum {
	POS_GUILOCK,
	POS_GUI,
	POS_KEY,
	POS_SECURE,
	POS_MODTAP,
	POS_TUNE,
	NUM_POS,
};

static struct remappr_behavior sv_cells[NUM_POS];
static struct remappr_keymap sv_km;

static void build_system_verbs(void)
{
	memset(sv_cells, 0, sizeof(sv_cells));
	sv_cells[POS_GUILOCK] = (struct remappr_behavior){
		.type = REMAPPR_BH_GUI_LOCK, .tap = REMAPPR_LOCK_TOGGLE};
	sv_cells[POS_GUI] =
		(struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_LGUI};
	sv_cells[POS_KEY] =
		(struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	sv_cells[POS_SECURE] = (struct remappr_behavior){
		.type = REMAPPR_BH_SECURE, .tap = REMAPPR_LOCK_TOGGLE};
	sv_cells[POS_MODTAP] = (struct remappr_behavior){
		.type = REMAPPR_BH_MOD_TAP, .hold = REMAPPR_MOD_LSHIFT, .tap = U_J};
	sv_cells[POS_TUNE] =
		(struct remappr_behavior){.type = REMAPPR_BH_TUNE_TERM, .tap = 50};
	sv_km = (struct remappr_keymap){
		.cells = sv_cells, .num_layers = 1, .num_positions = NUM_POS,
		.default_tapping_term_ms = 200,
	};
	eng_start(&sv_km);
}

ZTEST(system_verbs, test_guilock_masks_gui_modifier)
{
	build_system_verbs();

	press(POS_GUI, MS(0)); /* LGUI down -> report carries it */
	zassert_equal(cap_last()[0], REMAPPR_MOD_LGUI, "GUI present when unlocked");
	release(POS_GUI, MS(10));

	press(POS_GUILOCK, MS(20)); /* lock the GUI key out */
	release(POS_GUILOCK, MS(30));
	press(POS_GUI, MS(40)); /* held, but masked from the report */
	zassert_equal(cap_last()[0], 0, "GUI masked while locked");
	release(POS_GUI, MS(50));

	press(POS_GUILOCK, MS(60)); /* unlock */
	release(POS_GUILOCK, MS(70));
	press(POS_GUI, MS(80));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LGUI, "GUI back after unlock");
	release(POS_GUI, MS(90));
}

ZTEST(system_verbs, test_secure_swallows_input)
{
	build_system_verbs();

	press(POS_SECURE, MS(0)); /* lock input */
	release(POS_SECURE, MS(10));
	press(POS_KEY, MS(20)); /* A swallowed */
	release(POS_KEY, MS(30));
	zassert_false(cap_key_ever(U_A), "input swallowed while secure");

	press(POS_SECURE, MS(40)); /* unlock */
	release(POS_SECURE, MS(50));
	press(POS_KEY, MS(60)); /* A emitted again */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "input restored after unlock");
	release(POS_KEY, MS(70));
}

ZTEST(system_verbs, test_tunetapterm_overrides_term)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	build_system_verbs();

	/* Default term 200 ms: a ~60 ms hold stays a tap. */
	press(POS_MODTAP, MS(0));
	tick(MS(60));
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT),
		      "60ms < 200ms default => no hold yet");
	release(POS_MODTAP, MS(70)); /* resolves as a tap -> J */
	zassert_true(cap_key_ever(U_J), "short press -> tap");

	/* Tune the term down to 50 ms; now the same ~65 ms hold IS a hold. */
	press(POS_TUNE, MS(100));
	release(POS_TUNE, MS(110));
	press(POS_MODTAP, MS(120));
	tick(MS(185)); /* 65ms after the press > 50ms -> hold */
	zassert_true(cap_mods_ever(REMAPPR_MOD_LSHIFT),
		     "tuned-down term => hold fires early");
	release(POS_MODTAP, MS(200));
}

ZTEST_SUITE(system_verbs, NULL, NULL, NULL, NULL, NULL);
