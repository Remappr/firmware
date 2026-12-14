/*
 * Tap-dance suite (§43.4): REMAPPR_BH_TAP_DANCE counts taps of one position
 * within the inter-tap window and fires sub[count-1] (clamped) as a complete
 * tap, via the §43.3 sub-behavior invocation primitive. Covers single/double/
 * over-count taps, window timeout, and interrupt-by-other-key resolution.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* pos0 = tap-dance (1 tap => A, 2+ taps => B); pos1 = plain C (interrupter). */
static struct remappr_behavior cells[2];
static struct remappr_behavior subs[2];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	memset(subs, 0, sizeof(subs));

	subs[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	subs[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	cells[0] = (struct remappr_behavior){
		.type = REMAPPR_BH_TAP_DANCE,
		.tapping_term_ms = 200,
		.sub_index = 0,
		.sub_count = 2,
	};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 2,
		.subs = subs,
		.num_subs = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(tap_dance, test_single_tap_then_timeout)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	tick(MS(250)); /* window lapses => fire sub[0] = A */

	zassert_true(cap_key_ever(U_A), "1 tap => A");
	zassert_false(cap_key_ever(U_B), "B must not fire");
	zassert_equal(cap_last()[0], 0, "settles clean");
}

ZTEST(tap_dance, test_double_tap)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(0, MS(20));
	release(0, MS(30));
	tick(MS(250)); /* fire sub[1] = B */

	zassert_true(cap_key_ever(U_B), "2 taps => B");
	zassert_false(cap_key_ever(U_A), "A must not fire");
}

ZTEST(tap_dance, test_over_count_clamps_to_last)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(0, MS(20));
	release(0, MS(30));
	press(0, MS(40));
	release(0, MS(50));
	tick(MS(250)); /* 3 taps, only 2 subs => clamp to sub[1] = B */

	zassert_true(cap_key_ever(U_B), "3 taps clamp to last sub B");
	zassert_false(cap_key_ever(U_A), "A must not fire");
}

ZTEST(tap_dance, test_tap_resets_window)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	tick(MS(150));      /* still within window: no fire yet */
	zassert_false(cap_key_ever(U_A), "window not lapsed");
	zassert_false(cap_key_ever(U_B), "window not lapsed");

	press(0, MS(160));  /* second tap re-arms the window */
	release(0, MS(170));
	tick(MS(400));      /* now lapses => B */
	zassert_true(cap_key_ever(U_B), "second tap inside window => B");
}

ZTEST(tap_dance, test_interrupt_resolves_then_passes_key)
{
	build();
	press(0, MS(0));
	release(0, MS(10));
	press(1, MS(20)); /* other key ends the dance (1 tap => A), then C */

	zassert_true(cap_key_ever(U_A), "interrupt resolves single tap => A");
	zassert_true(cap_key_ever(U_C), "interrupting key still registers");

	/* A must appear before C in the settled trace. */
	int a_at = -1, c_at = -1;

	for (uint16_t i = 0; i < cap_count(); i++) {
		if (a_at < 0 && cap_has_key(i, U_A)) {
			a_at = i;
		}
		if (c_at < 0 && cap_has_key(i, U_C)) {
			c_at = i;
		}
	}
	zassert_true(a_at >= 0 && c_at >= 0 && a_at < c_at, "A fires before C");

	release(1, MS(30));
	zassert_false(cap_has_key(cap_count() - 1, U_C), "C released");
}

ZTEST(tap_dance, test_hold_to_timeout_fires_first_tap)
{
	build();
	press(0, MS(0)); /* held, never released */
	tick(MS(250));   /* window lapses => fire sub[0] = A as a tap */

	zassert_true(cap_key_ever(U_A), "held past window => single-tap action");
	zassert_equal(cap_last()[0], 0, "no key left stuck down");
}

ZTEST_SUITE(tap_dance, NULL, NULL, NULL, NULL, NULL);
