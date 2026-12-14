/*
 * Diagnostics collector glue tests (§20, Phase H): exercises the live-value
 * reads on native_sim — boot-state propagation, the module-section count, the
 * safe-mode boot counter, the hwinfo reset cause, a thread's stack high-water,
 * and the per-pool resource-headroom mapping. The pure wire codec is covered by
 * tests/diagnostics.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/diagnostics_svc.h>
#include <remappr/diagnostics.h>
#include <remappr/boot.h>
#include <remappr/role.h>
#include <remappr/safe_mode.h>
#include <remappr/module_mgr.h>
#include <remappr/resource_budget.h>

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <string.h>

/* A registered module so the section count is non-zero. */
static int tm_init(void)
{
	return 0;
}
REMAPPR_MODULE_DEFINE(diag_test_mod, .name = "diag", .init = tm_init);

/* In-RAM safe-mode backend. */
static struct remappr_safe_mode_state g_state;
static bool g_present;

static int be_load(void *ctx, void *dst, size_t len)
{
	ARG_UNUSED(ctx);
	if (!g_present) {
		return -1;
	}
	memcpy(dst, &g_state, len);
	return 0;
}

static int be_store(void *ctx, const void *src, size_t len)
{
	ARG_UNUSED(ctx);
	memcpy(&g_state, src, len);
	g_present = true;
	return 0;
}

static const struct remappr_safe_persist_backend g_be = {
	.ctx = NULL, .load = be_load, .store = be_store,
};

static void reset_backend(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&g_state, 0, sizeof(g_state));
	g_present = false;
}

ZTEST(diag_collect, test_null_inputs)
{
	struct remappr_diagnostics out;

	/* NULL out must not crash. */
	remappr_diagnostics_collect(NULL, NULL);

	memset(&out, 0xAA, sizeof(out));
	remappr_diagnostics_collect(NULL, &out);
	/* src NULL => zeroed snapshot. */
	zassert_equal(out.role, 0);
	zassert_equal(out.boot_attempts, 0);
	zassert_false(out.reset_cause_valid);
	zassert_false(out.budget_valid);
}

ZTEST(diag_collect, test_boot_state_propagates)
{
	struct remappr_boot_state bs = {0};

	bs.role.role            = REMAPPR_ROLE_DONGLE;
	bs.role.personality     = REMAPPR_PERSONALITY_KEYBOARD_NODE;
	bs.role.fallback        = true;
	bs.role.enabled_modules = 0x0000000Fu;
	bs.config_present       = true;
	bs.config_valid         = true;

	struct remappr_diag_sources src = {.boot = &bs};
	struct remappr_diagnostics out;

	remappr_diagnostics_collect(&src, &out);

	zassert_equal(out.role, (uint8_t)REMAPPR_ROLE_DONGLE);
	zassert_equal(out.personality, (uint8_t)REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_true(out.role_fallback);
	zassert_equal(out.enabled_modules, 0x0000000Fu);
	zassert_true(out.config_present);
	zassert_true(out.config_valid);
}

ZTEST(diag_collect, test_module_count)
{
	struct remappr_diagnostics out;
	struct remappr_diag_sources src = {0};

	remappr_diagnostics_collect(&src, &out);

	zassert_equal(out.module_count, (uint8_t)remappr_module_mgr_count());
	zassert_true(out.module_count >= 1, "the test module is registered");
}

ZTEST(diag_collect, test_reset_cause_read)
{
	struct remappr_diagnostics out;
	struct remappr_diag_sources src = {0};

	remappr_diagnostics_collect(&src, &out);

	/* native_sim hwinfo always answers (POR by default). */
	zassert_true(out.reset_cause_valid, "hwinfo reset cause read");
}

ZTEST(diag_collect, test_stack_high_water)
{
	struct remappr_diag_sources src = {.watch_thread = k_current_get()};
	struct remappr_diagnostics out;

	remappr_diagnostics_collect(&src, &out);

	zassert_true(out.stack_valid, "stack space read");
	zassert_true(out.stack_min_free > 0, "some stack free");
}

ZTEST(diag_collect, test_boot_attempts_from_safe_backend)
{
	g_state.magic = REMAPPR_SAFE_MODE_MAGIC;
	g_state.boot_attempts = 7;
	g_present = true;

	struct remappr_diag_sources src = {.safe = &g_be};
	struct remappr_diagnostics out;

	remappr_diagnostics_collect(&src, &out);

	zassert_equal(out.boot_attempts, 7);
}

ZTEST(diag_collect, test_budget_mapping)
{
	struct remappr_keymap km = {0};

	km.num_layers = 2;
	km.num_positions = 10; /* cells used = 20 */
	km.num_combos = 3;

	struct remappr_config_pools pools = {0};

	pools.cells_cap = 64;
	pools.combos_cap = 8;

	struct remappr_diag_sources src = {.keymap = &km, .pools = &pools};
	struct remappr_diagnostics out;

	remappr_diagnostics_collect(&src, &out);

	zassert_true(out.budget_valid);
	zassert_true(out.budget_ok, "20/64 cells, 3/8 combos -> ok");
	zassert_equal(out.pools[REMAPPR_DIAG_POOL_CELLS].used, 20);
	zassert_equal(out.pools[REMAPPR_DIAG_POOL_CELLS].capacity, 64);
	zassert_equal(out.pools[REMAPPR_DIAG_POOL_COMBOS].used, 3);
	zassert_equal(out.pools[REMAPPR_DIAG_POOL_COMBOS].capacity, 8);
}

ZTEST(diag_collect, test_budget_requires_both_sources)
{
	struct remappr_keymap km = {0};

	km.num_layers = 1;
	km.num_positions = 4;

	struct remappr_config_pools pools = {0};

	pools.cells_cap = 64;

	struct remappr_diagnostics out;

	/* keymap without pools -> budget left invalid */
	struct remappr_diag_sources km_only = {.keymap = &km};

	remappr_diagnostics_collect(&km_only, &out);
	zassert_false(out.budget_valid, "keymap only");

	/* pools without keymap -> budget left invalid */
	struct remappr_diag_sources pools_only = {.pools = &pools};

	remappr_diagnostics_collect(&pools_only, &out);
	zassert_false(out.budget_valid, "pools only");
}

ZTEST(diag_collect, test_v2_sources)
{
	struct remappr_diagnostics out;

	/* uptime is read from the kernel whenever src is non-NULL; battery + link
	 * are optional source pointers, absent here. */
	struct remappr_diag_sources none = {0};

	remappr_diagnostics_collect(&none, &out);
	zassert_true(out.uptime_valid, "uptime read from the kernel");
	zassert_false(out.battery_valid, "no battery source");
	zassert_false(out.link_valid, "no link source");

	uint8_t soc = 73;
	uint8_t link = REMAPPR_DIAG_LINK_UP;
	struct remappr_diag_sources src = {.battery_soc = &soc, .link_state = &link};

	remappr_diagnostics_collect(&src, &out);
	zassert_true(out.battery_valid);
	zassert_equal(out.battery_soc, 73);
	zassert_true(out.link_valid);
	zassert_equal(out.link_state, (uint8_t)REMAPPR_DIAG_LINK_UP);
}

ZTEST_SUITE(diag_collect, NULL, NULL, reset_backend, NULL, NULL);
