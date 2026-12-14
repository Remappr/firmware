/*
 * &pass: falls through to the layer below.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cells[4];
static struct remappr_keymap km;

static void start(uint8_t top_type)
{
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	cells[2] = (struct remappr_behavior){.type = top_type};
	cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	km = (struct remappr_keymap){
		.cells = cells, .num_layers = 2, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

ZTEST(behavior_packages, test_pass_falls_through)
{
	start(REMAPPR_BH_TRANS);
	press(1, MS(0));
	press(0, MS(10));
	zassert_true(cap_key_ever(U_A));
	release(0, MS(20));
	release(1, MS(30));
}
