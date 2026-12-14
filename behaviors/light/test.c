/*
 * &light: sends its lighting event on press.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static struct remappr_lighting_event got;
static int calls;

static void on_light(void *user, const struct remappr_lighting_event *ev)
{
	ARG_UNUSED(user);
	got = *ev;
	calls++;
}

ZTEST(behavior_packages, test_light_fires_on_press)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_LIGHTING, .tap = 3,
		.hold = 1, .tapping_term_ms = 300, .quick_tap_ms = 40,
		.require_prior_idle_ms = 50});
	calls = 0;
	remappr_engine_set_lighting_cb(&g_eng, on_light, NULL);
	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(calls, 1);
	zassert_equal(got.action, 3);
	zassert_equal(got.target, 1);
	zassert_equal(got.hue, 300);
	zassert_equal(got.sat, 40);
	zassert_equal(got.val, 50);
}
