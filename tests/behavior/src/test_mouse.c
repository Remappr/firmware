/*
 * Mouse-behavior suite (§44.3): REMAPPR_BH_MOUSE reports press/release edges
 * through the engine's mouse callback (op in `tap`, code in `hold`). The engine
 * holds the op for the position's lifetime so the release edge fires on key-up;
 * the app maps edges onto the mouse driver. No callback => no-op.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

struct mouse_ev {
	enum remappr_mouse_op op;
	uint8_t code;
	bool pressed;
};

#define MOUSE_CAP 16
static struct mouse_ev g_mev[MOUSE_CAP];
static uint8_t g_mev_count;

static void mouse_cb(void *user, enum remappr_mouse_op op, uint8_t code,
		     bool pressed)
{
	ARG_UNUSED(user);
	if (g_mev_count < MOUSE_CAP) {
		g_mev[g_mev_count++] =
			(struct mouse_ev){.op = op, .code = code, .pressed = pressed};
	}
}

/* pos0 = mouse_key(right), pos1 = mouse_move(up), pos2 = mouse_scroll(down). */
static struct remappr_behavior mo_cells[3];
static struct remappr_keymap mo_km;

static void build_mouse(bool with_cb)
{
	memset(mo_cells, 0, sizeof(mo_cells));
	mo_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOUSE,
						.tap = REMAPPR_MOUSE_KEY,
						.hold = REMAPPR_MBTN_RIGHT};
	mo_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_MOUSE,
						.tap = REMAPPR_MOUSE_MOVE,
						.hold = REMAPPR_MDIR_UP};
	mo_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_MOUSE,
						.tap = REMAPPR_MOUSE_SCROLL,
						.hold = REMAPPR_MDIR_DOWN};
	mo_km = (struct remappr_keymap){
		.cells = mo_cells, .num_layers = 1, .num_positions = 3,
		.default_tapping_term_ms = 200,
	};
	g_mev_count = 0;
	eng_start(&mo_km);
	if (with_cb) {
		remappr_engine_set_mouse_cb(&g_eng, mouse_cb, NULL);
	}
}

ZTEST(mouse, test_button_press_and_release_edges)
{
	build_mouse(true);

	press(0, MS(0)); /* button down edge */
	zassert_equal(g_mev_count, 1, "one edge on press");
	zassert_equal(g_mev[0].op, REMAPPR_MOUSE_KEY, "KEY op");
	zassert_equal(g_mev[0].code, REMAPPR_MBTN_RIGHT, "right button");
	zassert_true(g_mev[0].pressed, "press edge");

	release(0, MS(10)); /* button up edge */
	zassert_equal(g_mev_count, 2, "release edge fired");
	zassert_equal(g_mev[1].op, REMAPPR_MOUSE_KEY, "KEY op");
	zassert_equal(g_mev[1].code, REMAPPR_MBTN_RIGHT, "same button");
	zassert_false(g_mev[1].pressed, "release edge");
}

ZTEST(mouse, test_move_and_scroll_edges)
{
	build_mouse(true);

	press(1, MS(0)); /* move up */
	release(1, MS(10));
	press(2, MS(20)); /* scroll down */
	release(2, MS(30));

	zassert_equal(g_mev_count, 4, "two press + two release edges");
	zassert_equal(g_mev[0].op, REMAPPR_MOUSE_MOVE, "move op");
	zassert_equal(g_mev[0].code, REMAPPR_MDIR_UP, "up");
	zassert_true(g_mev[0].pressed);
	zassert_false(g_mev[1].pressed, "move release");
	zassert_equal(g_mev[2].op, REMAPPR_MOUSE_SCROLL, "scroll op");
	zassert_equal(g_mev[2].code, REMAPPR_MDIR_DOWN, "down");
	zassert_true(g_mev[2].pressed);
	zassert_false(g_mev[3].pressed, "scroll release");
}

ZTEST(mouse, test_no_callback_is_noop)
{
	build_mouse(false);

	press(0, MS(0)); /* must not crash */
	release(0, MS(10));
	zassert_equal(g_mev_count, 0, "no callback => no edges");
	zassert_equal(cap_last()[0], 0, "no keyboard output");
}

ZTEST_SUITE(mouse, NULL, NULL, NULL, NULL, NULL);
