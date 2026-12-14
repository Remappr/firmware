/*
 * Combo interceptor suite: fire on simultaneous press, flush on timeout, and
 * abort when a non-member key intervenes (§28 front-of-pipeline stage).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[3];
static const uint16_t combo_pos[] = {0, 1};
static struct remappr_combo combos[1];
static struct remappr_keymap km;

static void build(void)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};

	combos[0] = (struct remappr_combo){
		.positions = combo_pos,
		.num_positions = 2,
		.timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER,
		.output = {.type = REMAPPR_BH_KEY, .tap = U_X},
	};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 3,
		.combos = combos,
		.num_combos = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(combos, test_fires_on_simultaneous_press)
{
	build();
	press(0, MS(0));
	press(1, MS(10)); /* within 50 ms window => combo X */

	zassert_true(cap_key_ever(U_X), "combo emitted X");
	zassert_false(cap_key_ever(U_A), "member A suppressed");
	zassert_false(cap_key_ever(U_B), "member B suppressed");

	release(0, MS(20)); /* first member release ends the combo */
	zassert_equal(cap_last()[0], 0, "combo released");
	zassert_false(cap_has_key(cap_count() - 1, U_X), "X up");
}

ZTEST(combos, test_timeout_flushes_as_normal_keys)
{
	build();
	press(0, MS(0));
	tick(MS(60)); /* window elapsed without the second key */

	zassert_true(cap_key_ever(U_A), "lone member fell through to A");
	zassert_false(cap_key_ever(U_X), "combo did not fire");
}

ZTEST(combos, test_noncombo_key_aborts)
{
	build();
	press(0, MS(0));
	press(2, MS(10)); /* pos2 is not in the combo => abort + flush */

	zassert_true(cap_key_ever(U_A), "A flushed");
	zassert_true(cap_key_ever(U_C), "C emitted");
	zassert_false(cap_key_ever(U_X), "combo did not fire");
}

ZTEST_SUITE(combos, NULL, NULL, NULL, NULL, NULL);
