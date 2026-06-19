/*
 * Module manager pure-logic tests (§5/§7): enablement decisions and the
 * init/start/stop drive over a synthetic module array.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/module.h>
#include <zephyr/ztest.h>

static int init_calls;
static int start_calls;
static int stop_calls;

static int fake_init(void)
{
	init_calls++;
	return 0;
}
static int fake_start(void)
{
	start_calls++;
	return 0;
}
static int fake_stop(void)
{
	stop_calls++;
	return 0;
}
static int fail_init(void)
{
	init_calls++;
	return -5;
}

ZTEST(module_mgr, test_enabled_logic)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_RGB | REMAPPR_CAP_USB_HID};
	struct remappr_module core = {.required_caps = 0, .request_bits = 0};
	struct remappr_module rgb = {.required_caps = REMAPPR_CAP_RGB,
				     .request_bits = REMAPPR_CAP_RGB};
	struct remappr_module ble = {.required_caps = REMAPPR_CAP_BLE,
				     .request_bits = REMAPPR_CAP_BLE};

	zassert_true(remappr_module_enabled(&core, &board, 0));            /* always on */
	zassert_true(remappr_module_enabled(&rgb, &board, REMAPPR_CAP_RGB)); /* req + hw */
	zassert_false(remappr_module_enabled(&rgb, &board, 0));            /* not requested */
	zassert_false(remappr_module_enabled(&ble, &board, REMAPPR_CAP_BLE)); /* no hw */
}

ZTEST(module_mgr, test_apply_drives_lifecycle)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_RGB};
	struct remappr_module mods[] = {
		{.name = "on",
		 .required_caps = REMAPPR_CAP_RGB,
		 .request_bits = REMAPPR_CAP_RGB,
		 .init = fake_init,
		 .start = fake_start,
		 .stop = fake_stop},
		{.name = "off",
		 .required_caps = REMAPPR_CAP_BLE,
		 .request_bits = REMAPPR_CAP_BLE,
		 .init = fake_init,
		 .start = fake_start,
		 .stop = fake_stop},
	};

	init_calls = start_calls = stop_calls = 0;
	int rc = remappr_module_apply_array(mods, 2, &board, REMAPPR_CAP_RGB | REMAPPR_CAP_BLE);

	zassert_equal(rc, 0);
	zassert_equal(init_calls, 1);  /* only "on" */
	zassert_equal(start_calls, 1);
	zassert_equal(stop_calls, 1);  /* "off" stopped (no BLE hardware) */
}

ZTEST(module_mgr, test_apply_reports_first_error_and_continues)
{
	struct remappr_capabilities board = {.bits = REMAPPR_CAP_RGB | REMAPPR_CAP_USB_HID};
	struct remappr_module mods[] = {
		{.name = "bad",
		 .required_caps = REMAPPR_CAP_RGB,
		 .init = fail_init,
		 .start = fake_start},
		{.name = "good",
		 .required_caps = REMAPPR_CAP_USB_HID,
		 .init = fake_init,
		 .start = fake_start},
	};

	init_calls = start_calls = stop_calls = 0;
	int rc = remappr_module_apply_array(mods, 2, &board, 0);

	zassert_equal(rc, -5);          /* first error surfaced */
	zassert_equal(init_calls, 2);   /* both attempted (one bad doesn't block) */
	zassert_equal(start_calls, 1);  /* bad's start skipped; good's ran */
}

ZTEST_SUITE(module_mgr, NULL, NULL, NULL, NULL, NULL);
