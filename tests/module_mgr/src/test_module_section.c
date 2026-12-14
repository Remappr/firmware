/*
 * Module manager link-time registration test (§5/§7): modules registered via
 * REMAPPR_MODULE_DEFINE land in the iterable section, and remappr_module_mgr_run
 * walks + drives them per board capabilities.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/module_mgr.h>
#include <zephyr/ztest.h>

static int a_init;
static int a_start;
static int b_init;
static int b_stop;

static int a_init_fn(void)
{
	a_init++;
	return 0;
}
static int a_start_fn(void)
{
	a_start++;
	return 0;
}
static int b_init_fn(void)
{
	b_init++;
	return 0;
}
static int b_stop_fn(void)
{
	b_stop++;
	return 0;
}

/* Core, always-on once present. */
REMAPPR_MODULE_DEFINE(test_mod_a, .name = "a", .init = a_init_fn, .start = a_start_fn);

/* Needs BLE hardware + a BLE request. */
REMAPPR_MODULE_DEFINE(test_mod_b, .name = "b", .required_caps = REMAPPR_CAP_BLE,
		      .request_bits = REMAPPR_CAP_BLE, .init = b_init_fn, .stop = b_stop_fn);

ZTEST(module_section, test_run_drives_registered_modules)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_USB_HID}; /* no BLE */

	zassert_true(remappr_module_mgr_count() >= 2);

	a_init = a_start = b_init = b_stop = 0;
	int rc = remappr_module_mgr_run(&board, 0);

	zassert_equal(rc, 0);
	zassert_equal(a_init, 1);   /* always-on ran */
	zassert_equal(a_start, 1);
	zassert_equal(b_init, 0);   /* BLE absent → not started */
	zassert_equal(b_stop, 1);   /* and stopped */
}

ZTEST_SUITE(module_section, NULL, NULL, NULL, NULL, NULL);
