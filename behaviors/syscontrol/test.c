/*
 * &syscontrol: the usage on press, and 0 when its owner releases.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static uint16_t sent[8];
static uint8_t count;

static void on_usage(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	if (count < ARRAY_SIZE(sent)) {
		sent[count++] = usage;
	}
}

ZTEST(behavior_packages, test_syscontrol_last_press_owns)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_SYS_CTRL, .tap = 0x0082});
	pkg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_SYS_CTRL, .tap = 0x0081};
	count = 0;
	remappr_engine_set_sysctrl_cb(&g_eng, on_usage, NULL);
	press(0, MS(0));
	press(1, MS(10));
	release(0, MS(20)); /* not the owner: nothing sent */
	release(1, MS(30));
	zassert_equal(count, 3);
	zassert_equal(sent[0], 0x0082);
	zassert_equal(sent[1], 0x0081);
	zassert_equal(sent[2], 0);
}
