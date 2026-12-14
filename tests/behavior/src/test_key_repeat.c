/*
 * Key-repeat suite (§44.3): REMAPPR_BH_KEY_REPEAT re-emits the last emitted real
 * key plus the modifiers that were visible alongside it (repeat-key). It is
 * held while the repeat key is down and undone on its release. A no-op until
 * something has been emitted.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* L0: pos0 = A, pos1 = KEY_REPEAT, pos2 = LSHIFT (held mod), pos3 = B. */
static struct remappr_behavior kr_cells[4];
static struct remappr_keymap kr_km;

static void build_key_repeat(void)
{
	memset(kr_cells, 0, sizeof(kr_cells));
	kr_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	kr_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY_REPEAT};
	kr_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY,
						.tap = U_LSHIFT};
	kr_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	kr_km = (struct remappr_keymap){
		.cells = kr_cells, .num_layers = 1, .num_positions = 4,
		.default_tapping_term_ms = 200,
	};
	eng_start(&kr_km);
}

ZTEST(key_repeat, test_repeat_replays_last_key)
{
	build_key_repeat();

	press(0, MS(0)); /* A */
	release(0, MS(10));

	press(1, MS(20)); /* repeat -> A again */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "repeat emits A");
	release(1, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_A), "release clears A");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(key_repeat, test_repeat_tracks_most_recent)
{
	build_key_repeat();

	press(0, MS(0)); /* A */
	release(0, MS(10));
	press(3, MS(20)); /* B becomes the most recent */
	release(3, MS(30));

	press(1, MS(40)); /* repeat -> B, not A */
	zassert_true(cap_has_key(cap_count() - 1, U_B), "repeats latest (B)");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "not the older A");
	release(1, MS(50));
}

ZTEST(key_repeat, test_repeat_carries_mods)
{
	build_key_repeat();

	press(2, MS(0)); /* hold LSHIFT */
	press(0, MS(10)); /* Shift+A */
	release(0, MS(20));
	release(2, MS(30)); /* release Shift */

	press(1, MS(40)); /* repeat -> must replay Shift+A together */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "repeat emits A");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "repeat re-asserts Shift");
	release(1, MS(50));
	zassert_equal(cap_last()[0], 0, "settles clean (no stuck mod)");
}

ZTEST(key_repeat, test_repeat_before_any_key_is_noop)
{
	build_key_repeat();

	press(1, MS(0)); /* nothing emitted yet */
	release(1, MS(10));
	zassert_false(cap_key_ever(U_A), "no phantom key");
	zassert_equal(cap_last()[0], 0, "no phantom mod");
}

ZTEST_SUITE(key_repeat, NULL, NULL, NULL, NULL, NULL);
