/*
 * &mouse: presses on the key's press and releases on its release.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "package_test.h"

static int last_op = -1, last_code = -1, edges;
static bool last_pressed;

static void on_mouse(void *user, enum remappr_mouse_op op, uint8_t code, bool pressed)
{
	ARG_UNUSED(user);
	last_op = op;
	last_code = code;
	last_pressed = pressed;
	edges++;
}

ZTEST(behavior_packages, test_mouse_two_edges)
{
	pkg_start((struct remappr_behavior){.type = REMAPPR_BH_MOUSE,
		.tap = REMAPPR_MOUSE_KEY, .hold = REMAPPR_MBTN_RIGHT});
	edges = 0;
	remappr_engine_set_mouse_cb(&g_eng, on_mouse, NULL);
	press(0, MS(0));
	zassert_equal(edges, 1);
	zassert_true(last_pressed);
	zassert_equal(last_op, REMAPPR_MOUSE_KEY);
	zassert_equal(last_code, REMAPPR_MBTN_RIGHT);
	release(0, MS(10));
	zassert_equal(edges, 2);
	zassert_false(last_pressed);
	zassert_equal(last_code, REMAPPR_MBTN_RIGHT);
}
