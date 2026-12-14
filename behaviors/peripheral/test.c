/*
 * &peripheral: sends its verb to the driver sink on press.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static int kind = -1, code = -1, calls;

static void on_peripheral(void *user, enum remappr_peripheral_kind k, uint16_t c)
{
	ARG_UNUSED(user);
	kind = k;
	code = c;
	calls++;
}

ZTEST(behavior_packages, test_peripheral_fires_on_press)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_PERIPHERAL,
		.tap = REMAPPR_PERIPH_HAPTIC, .hold = 7});
	calls = 0;
	remappr_engine_set_peripheral_cb(&g_eng, on_peripheral, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(calls, 1);
	zassert_equal(kind, REMAPPR_PERIPH_HAPTIC);
	zassert_equal(code, 7);
}
