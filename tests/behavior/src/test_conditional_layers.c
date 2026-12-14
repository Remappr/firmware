/*
 * Conditional-layers suite (§44.3, tri-layer): while every layer in a
 * conditional's if-set is active, its then-layer is auto-activated; it drops
 * once the set no longer holds. The engine reconciles conditionals before each
 * press resolves (resolve_cell is the only consumer of the active-layer set).
 *
 * Fixture: 4 layers x 3 positions. pos0 = MO(raise=1), pos1 = MO(lower=2),
 * pos2 differs per layer (A/B/C/D). Conditional: if {1,2} then 3.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static struct remappr_behavior cl_cells[12]; /* 4 layers * 3 positions */
static const uint8_t cl_if12[] = {1, 2};
static struct remappr_conditional cl_conds[1];
static struct remappr_keymap cl_km;

static void build_conditional(void)
{
	memset(cl_cells, 0, sizeof(cl_cells));
	/* L0 */
	cl_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY,
						.hold = 1};
	cl_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY,
						.hold = 2};
	cl_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	/* L1 (raise): pos2 = B, layer keys transparent */
	cl_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cl_cells[4] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cl_cells[5] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	/* L2 (lower): pos2 = C */
	cl_cells[6] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cl_cells[7] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cl_cells[8] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_C};
	/* L3 (adjust): pos2 = D */
	cl_cells[9] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cl_cells[10] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cl_cells[11] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_D};

	cl_conds[0] = (struct remappr_conditional){
		.if_layers = cl_if12, .num_if = 2, .then_layer = 3};

	cl_km = (struct remappr_keymap){
		.cells = cl_cells, .num_layers = 4, .num_positions = 3,
		.conditionals = cl_conds, .num_conditionals = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&cl_km);
}

ZTEST(conditional_layers, test_tri_layer_activates)
{
	build_conditional();

	press(0, MS(0));  /* raise on  (layer 1) */
	press(1, MS(10)); /* lower on  (layer 2) */
	press(2, MS(20)); /* both held => conditional layer 3 => D */
	zassert_true(cap_has_key(cap_count() - 1, U_D), "tri-layer => D");
	zassert_false(cap_has_key(cap_count() - 1, U_B), "not raise B");
	zassert_false(cap_has_key(cap_count() - 1, U_C), "not lower C");
	release(2, MS(30));
}

ZTEST(conditional_layers, test_single_layer_no_condition)
{
	build_conditional();

	press(0, MS(0));  /* raise only */
	press(2, MS(10)); /* condition not met => layer 1 => B */
	zassert_true(cap_has_key(cap_count() - 1, U_B), "raise only => B");
	zassert_false(cap_has_key(cap_count() - 1, U_D), "no adjust D");
	release(2, MS(20));
}

ZTEST(conditional_layers, test_release_breaks_condition)
{
	build_conditional();

	press(0, MS(0));  /* raise */
	press(1, MS(10)); /* lower */
	press(2, MS(20)); /* => D via condition */
	zassert_true(cap_has_key(cap_count() - 1, U_D), "tri-layer => D");
	release(2, MS(30));

	release(0, MS(40)); /* drop raise: condition no longer holds */
	press(2, MS(50));   /* lower only => C (adjust reconciled away) */
	zassert_true(cap_has_key(cap_count() - 1, U_C), "lower only => C");
	zassert_false(cap_has_key(cap_count() - 1, U_D), "adjust dropped");
	release(2, MS(60));
}

ZTEST_SUITE(conditional_layers, NULL, NULL, NULL, NULL, NULL);
