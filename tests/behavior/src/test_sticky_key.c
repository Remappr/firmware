/*
 * Sticky-key suite (§5.2-A): REMAPPR_BH_STICKY_KEY arms a one-shot key usage —
 * pressed into the report immediately, held until the next key that consumes
 * it releases (sticky-mod semantics for an arbitrary usage). A modifier usage
 * routes to the sticky-mod path so &sk LSHIFT behaves exactly like a sticky
 * modifier.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* pos0 = sticky key (or sticky mod-usage), pos1 = A, pos2 = B. */
static struct remappr_behavior cells[3];
static struct remappr_keymap km;

static void build(uint16_t sticky_usage)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_STICKY_KEY,
					     .tap = sticky_usage};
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

ZTEST(sticky_key, test_one_shot_key_spans_next_key)
{
	build(U_X);

	/* Tap the sticky key: X goes down and STAYS down past its release. */
	press(0, MS(0));
	release(0, MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_X),
		     "X still held after the sticky key's own release");

	/* The next key consumes it: some report carries X and A together. */
	press(1, MS(20));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A pressed");
	zassert_true(cap_has_key(cap_count() - 1, U_X),
		     "one-shot X spans the consuming press");

	/* The consumer's release clears the one-shot with it. */
	release(1, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_X), "X cleared");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
	zassert_equal(cap_last()[0], 0, "settles clean");

	/* One-shot means ONE shot: a second key sees no X. */
	press(2, MS(40));
	zassert_false(cap_has_key(cap_count() - 1, U_X),
		      "consumed one-shot must not re-fire");
	release(2, MS(50));
}

ZTEST(sticky_key, test_release_after_expires_unconsumed)
{
	build(U_LSHIFT); /* mod-usage sticky via the sticky-mod path */
	cells[0].tapping_term_ms = 500; /* per-record release-after = 500ms */
	eng_start(&km);

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "sticky shift armed");

	tick(MS(520)); /* past the release-after, still unconsumed */
	zassert_equal(cap_last()[0], 0, "unconsumed sticky auto-released");

	press(1, MS(600)); /* next key sees no lingering sticky mod */
	zassert_equal(cap_mods(cap_count() - 1), 0, "no lingering sticky");
	release(1, MS(610));
}

ZTEST(sticky_key, test_release_after_uses_keymap_default)
{
	build(U_LSHIFT);
	km.sticky_release_default_ms = 300; /* record term 0 => keymap default */
	eng_start(&km);

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "armed");

	tick(MS(320)); /* past the default release-after */
	zassert_equal(cap_last()[0], 0, "keymap-default release-after fired");
}

ZTEST(sticky_key, test_consumed_before_release_after)
{
	build(U_LSHIFT);
	cells[0].tapping_term_ms = 500;
	eng_start(&km);

	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(50)); /* consume well within the window */
	zassert_equal(cap_mods(cap_count() - 1), REMAPPR_MOD_LSHIFT,
		      "shift applied to the consuming key");
	release(1, MS(60));
	zassert_equal(cap_last()[0], 0, "cleared on consumer release");

	tick(MS(600)); /* past the old deadline: must not re-fire */
	zassert_equal(cap_last()[0], 0, "no spurious sticky after consume");
}

ZTEST(sticky_key, test_modifier_usage_routes_to_sticky_mods)
{
	build(U_LSHIFT);

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT,
		      "sticky shift armed via the mod path");

	press(1, MS(20)); /* consuming key: A with shift */
	zassert_true(cap_has_key(cap_count() - 1, U_A), "A pressed");
	zassert_true((cap_mods(cap_count() - 1) & REMAPPR_MOD_LSHIFT) != 0,
		     "one-shot shift spans the consuming press");

	release(1, MS(30));
	zassert_equal(cap_last()[0], 0, "shift cleared with the consumer");
}

ZTEST_SUITE(sticky_key, NULL, NULL, NULL, NULL, NULL);
