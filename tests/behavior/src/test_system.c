/*
 * System-behavior suite (§44.3): REMAPPR_BH_SYSTEM fires a device action
 * (reset / bootloader / soft-off, carried in `tap`) on press via the engine's
 * registered system callback. Without a callback the behavior is a no-op.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

#define SYS_CAP_MAX 8
static enum remappr_system_action g_sys[SYS_CAP_MAX];
static uint8_t g_sys_count;

static void sys_cb(void *user, enum remappr_system_action action)
{
	ARG_UNUSED(user);
	if (g_sys_count < SYS_CAP_MAX) {
		g_sys[g_sys_count++] = action;
	}
}

/* pos0 = reset, pos1 = bootloader, pos2 = soft_off. */
static struct remappr_behavior sy_cells[3];
static struct remappr_keymap sy_km;

static void build_system(bool with_cb)
{
	memset(sy_cells, 0, sizeof(sy_cells));
	sy_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_SYSTEM,
						.tap = REMAPPR_SYS_RESET};
	sy_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_SYSTEM,
						.tap = REMAPPR_SYS_BOOTLOADER};
	sy_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_SYSTEM,
						.tap = REMAPPR_SYS_SOFT_OFF};
	sy_km = (struct remappr_keymap){
		.cells = sy_cells, .num_layers = 1, .num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	g_sys_count = 0;
	eng_start(&sy_km);
	if (with_cb) {
		remappr_engine_set_system_cb(&g_eng, sys_cb, NULL);
	}
}

ZTEST(system, test_fires_action_on_press)
{
	build_system(true);

	press(1, MS(0)); /* bootloader */
	zassert_equal(g_sys_count, 1, "one action fired");
	zassert_equal(g_sys[0], REMAPPR_SYS_BOOTLOADER, "bootloader action");
	release(1, MS(10));
	zassert_equal(g_sys_count, 1, "release does not re-fire");

	/* No HID output is produced by a system behavior. */
	zassert_equal(cap_last()[0], 0, "no mods");
}

ZTEST(system, test_each_action_code)
{
	build_system(true);

	press(0, MS(0));
	release(0, MS(5));
	press(2, MS(10));
	release(2, MS(15));
	zassert_equal(g_sys_count, 2, "two actions");
	zassert_equal(g_sys[0], REMAPPR_SYS_RESET, "reset");
	zassert_equal(g_sys[1], REMAPPR_SYS_SOFT_OFF, "soft_off");
}

ZTEST(system, test_no_callback_is_noop)
{
	build_system(false); /* no system_cb registered */

	press(0, MS(0)); /* must not crash, nothing recorded */
	release(0, MS(10));
	zassert_equal(g_sys_count, 0, "no callback => no action");
	zassert_equal(cap_last()[0], 0, "no output");
}

/* ext-power on/off (§44.3): the absolute-state device verbs forward their action
 * code through the same system callback as toggle. pos0 = on, pos1 = off. */
static struct remappr_behavior ep_cells[2];
static struct remappr_keymap ep_km;

ZTEST(system, test_ext_power_on_off_forwarded)
{
	memset(ep_cells, 0, sizeof(ep_cells));
	ep_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_SYSTEM,
						.tap = REMAPPR_SYS_EXT_POWER_ON};
	ep_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_SYSTEM,
						.tap = REMAPPR_SYS_EXT_POWER_OFF};
	ep_km = (struct remappr_keymap){
		.cells = ep_cells, .num_layers = 1, .num_positions = 2,
		.default_tapping_term_ms = 200,
	};
	g_sys_count = 0;
	eng_start(&ep_km);
	remappr_engine_set_system_cb(&g_eng, sys_cb, NULL);

	press(0, MS(0));
	release(0, MS(5));
	press(1, MS(10));
	release(1, MS(15));
	zassert_equal(g_sys_count, 2, "two actions");
	zassert_equal(g_sys[0], REMAPPR_SYS_EXT_POWER_ON, "ext_power_on");
	zassert_equal(g_sys[1], REMAPPR_SYS_EXT_POWER_OFF, "ext_power_off");
}

ZTEST_SUITE(system, NULL, NULL, NULL, NULL, NULL);
