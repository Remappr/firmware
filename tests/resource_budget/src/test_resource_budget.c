/*
 * Resource budget tests (§15): headroom reporting (used/capacity per pool) and
 * over-budget rejection, over a synthetic decoded keymap + pool capacities.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/resource_budget.h>
#include <zephyr/ztest.h>

/* A keymap with known counts; pointer fields are unused by the budget. */
static struct remappr_keymap make_keymap(uint8_t layers, uint16_t positions, uint8_t combos)
{
	struct remappr_keymap km = {0};

	km.num_layers = layers;
	km.num_positions = positions;
	km.num_combos = combos;
	km.num_subs = 1;
	km.num_macros = 2;
	km.num_conditionals = 1;
	km.num_key_overrides = 0;
	km.num_leaders = 1;
	return km;
}

static struct remappr_config_pools make_pools(void)
{
	struct remappr_config_pools pools = {0};

	pools.cells_cap = 64;
	pools.combos_cap = 8;
	pools.subs_cap = 4;
	pools.macros_cap = 4;
	pools.conditionals_cap = 2;
	pools.key_overrides_cap = 2;
	pools.leaders_cap = 2;
	return pools;
}

ZTEST(resource_budget, test_headroom_within_budget)
{
	struct remappr_keymap km = make_keymap(2, 10, 3); /* cells = 20 */
	struct remappr_config_pools pools = make_pools();
	struct remappr_resource_budget b;

	remappr_budget_from_keymap(&km, &pools, &b);

	zassert_equal(b.cells.used, 20U);
	zassert_equal(b.cells.capacity, 64U);
	zassert_equal(b.combos.used, 3U);
	zassert_equal(b.combos.capacity, 8U);
	zassert_equal(b.macros.used, 2U);
	zassert_equal(b.leaders.used, 1U);

	zassert_true(remappr_budget_ok(&b));
	zassert_is_null(remappr_budget_overflow(&b));
	zassert_equal(remappr_budget_check(&km, &pools, &b), REMAPPR_CONFIG_OK);
}

/* Encoder bindings are a budgeted pool too (they were missing from the report). */
ZTEST(resource_budget, test_encoders_reported_and_budgeted)
{
	struct remappr_keymap km = make_keymap(2, 10, 3);
	struct remappr_config_pools pools = make_pools();
	struct remappr_resource_budget b;

	km.num_encoders = 3;
	pools.encoders_cap = 2;
	zassert_equal(remappr_budget_check(&km, &pools, &b), REMAPPR_CONFIG_ERR_BUDGET);
	zassert_equal(b.encoders.used, 3U);
	zassert_equal(b.encoders.capacity, 2U);
	zassert_mem_equal(remappr_budget_overflow(&b), "encoders", 9);
}

/* Slider bindings (TBL_SLIDER) are budgeted like encoder bindings. */
ZTEST(resource_budget, test_sliders_reported_and_budgeted)
{
	struct remappr_keymap km = make_keymap(2, 10, 3);
	struct remappr_config_pools pools = make_pools();
	struct remappr_resource_budget b;

	km.num_sliders = 2;
	pools.sliders_cap = 2;
	zassert_equal(remappr_budget_check(&km, &pools, &b), REMAPPR_CONFIG_OK);
	zassert_equal(b.sliders.used, 2U);
	zassert_equal(b.sliders.capacity, 2U);

	km.num_sliders = 3;
	zassert_equal(remappr_budget_check(&km, &pools, &b), REMAPPR_CONFIG_ERR_BUDGET);
	zassert_mem_equal(remappr_budget_overflow(&b), "sliders", 8);
}

ZTEST(resource_budget, test_combos_over_budget)
{
	struct remappr_keymap km = make_keymap(2, 10, 20); /* 20 > combos_cap 8 */
	struct remappr_config_pools pools = make_pools();
	struct remappr_resource_budget b;

	zassert_equal(remappr_budget_check(&km, &pools, &b), REMAPPR_CONFIG_ERR_BUDGET);
	zassert_false(remappr_budget_ok(&b));
	zassert_not_null(remappr_budget_overflow(&b));
	zassert_mem_equal(remappr_budget_overflow(&b), "combos", 7);
}

ZTEST(resource_budget, test_cells_over_budget_reported_first)
{
	struct remappr_keymap km = make_keymap(20, 10, 20); /* cells 200 > 64 */
	struct remappr_config_pools pools = make_pools();
	struct remappr_resource_budget b;

	/* cells precedes combos in the struct, so it is reported first. */
	zassert_equal(remappr_budget_check(&km, &pools, &b), REMAPPR_CONFIG_ERR_BUDGET);
	zassert_mem_equal(remappr_budget_overflow(&b), "cells", 6);
}

ZTEST_SUITE(resource_budget, NULL, NULL, NULL, NULL, NULL);
