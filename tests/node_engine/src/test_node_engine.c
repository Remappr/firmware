/*
 * The mouse/joystick shared input runtime (app/remappr/src/node/engine,
 * behavior-editing plan §1): a config without a keymap keeps every button
 * native, a keymap's transparent base runs the native control, &mouse and
 * &block route through the engine, a refused config leaves the running keymap
 * alone, and the limits come from the pools the decoder fills.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/behavior.h>
#include <remappr/config_blob.h>
#include <remappr/mouse.h>

#include "blob_builder.h"
#include "engine/node_engine.h"

#define POSITIONS REMAPPR_MOUSE_BUTTONS

#define SKIP_WITHOUT_COMBOS()                                                  \
	do {                                                                   \
		if (!IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_COMBOS)) {             \
			ztest_test_skip();                                     \
			return;                                                \
		}                                                              \
	} while (0)

static int native_down[POSITIONS];
static int native_up[POSITIONS];
static int mouse_edges;
static uint8_t mouse_code;
static bool mouse_pressed;

static void on_native(uint16_t pos, bool pressed)
{
	zassert_true(pos < POSITIONS);
	(pressed ? native_down : native_up)[pos]++;
}

static void on_mouse(void *user, enum remappr_mouse_op op, uint8_t code, bool pressed)
{
	ARG_UNUSED(user);
	zassert_equal(op, REMAPPR_MOUSE_KEY);
	mouse_edges++;
	mouse_code = code;
	mouse_pressed = pressed;
}

static struct bb blob;

/* Behaviors: 0 transparent, 1 &mouse KEY middle, 2 &block. Position 0 is the
 * middle button, 1 is blocked, the rest stay native. With @p combo, positions
 * 0 + 5 are a combo that blocks. */
static void build(uint16_t positions, bool combo)
{
	uint16_t idx[POSITIONS + 1] = {0};

	idx[0] = 1;
	idx[1] = 2;
	bb_init(&blob);
	bb_layer(&blob, 1, positions, 200, 0);
	bb_behaviors_begin(&blob, 3);
	bb_behavior(&blob, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(&blob, REMAPPR_BH_MOUSE, 0, 0, REMAPPR_MOUSE_KEY, REMAPPR_MBTN_MIDDLE,
		    0, 0, 0);
	bb_behavior(&blob, REMAPPR_BH_NONE, 0, 0, 0, 0, 0, 0, 0);
	bb_behaviors_end(&blob);
	bb_bindings(&blob, idx, positions);
	if (combo) {
		static const uint16_t chord[] = {0, 5};

		bb_combos_begin(&blob, 1);
		bb_combo(&blob, chord, ARRAY_SIZE(chord), 50, REMAPPR_COMBO_ANY_LAYER, 2);
		bb_combos_end(&blob);
	}
	bb_finalize(&blob, 1, 1, 7);
}

/* A valid config with no keymap table. */
static void build_empty(void)
{
	bb_init(&blob);
	bb_finalize(&blob, 1, 1, 3);
}

static void reset(void *f)
{
	ARG_UNUSED(f);
	memset(native_down, 0, sizeof(native_down));
	memset(native_up, 0, sizeof(native_up));
	mouse_edges = 0;
	node_engine_init(&(const struct node_engine_desc){
		.positions = POSITIONS, .native = on_native, .mouse = on_mouse,
	});
}

ZTEST(node_engine, test_no_keymap_is_native)
{
	zassert_ok(node_engine_apply(NULL, 0));
	zassert_false(node_engine_owns(0));

	build_empty();
	zassert_ok(node_engine_check(blob.buf, blob.len, NULL, 0));
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	for (uint16_t p = 0; p < POSITIONS; p++) {
		zassert_false(node_engine_owns(p), "position %u stays native", p);
	}
}

ZTEST(node_engine, test_keymap_routes_buttons)
{
	build(POSITIONS, false);
	zassert_ok(node_engine_check(blob.buf, blob.len, NULL, 0));
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	zassert_true(node_engine_owns(0) && node_engine_owns(POSITIONS - 1));

	node_engine_edge(3, true); /* transparent: native */
	node_engine_edge(3, false);
	zassert_equal(native_down[3], 1);
	zassert_equal(native_up[3], 1);

	node_engine_edge(0, true); /* &mouse KEY middle */
	zassert_equal(mouse_edges, 1);
	zassert_true(mouse_pressed);
	zassert_equal(mouse_code, REMAPPR_MBTN_MIDDLE);
	node_engine_edge(0, false);
	zassert_equal(mouse_edges, 2);
	zassert_false(mouse_pressed);

	node_engine_edge(1, true); /* &block: consumed, never native */
	node_engine_edge(1, false);
	zassert_equal(native_down[1] + native_up[1], 0);
	zassert_equal(native_down[0] + native_up[0], 0, "a bound button is not native");
}

ZTEST(node_engine, test_new_config_releases_held_native_once)
{
	build(POSITIONS, false);
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	node_engine_edge(4, true);
	zassert_equal(native_down[4], 1);

	build_empty();
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	zassert_equal(native_up[4], 1, "the swap released it");
	zassert_false(node_engine_owns(4));
}

ZTEST(node_engine, test_refused_config_keeps_running_keymap)
{
	build(POSITIONS, false);
	zassert_ok(node_engine_apply(blob.buf, blob.len));

	build(POSITIONS + 1, false); /* one position past the buttons */
	zassert_equal(node_engine_check(blob.buf, blob.len, NULL, 0), REMAPPR_CONFIG_ERR_BOUNDS);

	node_engine_edge(0, true);
	zassert_equal(mouse_edges, 1, "the running keymap still plays");
	node_engine_edge(0, false);
}

ZTEST(node_engine, test_combo_on_direct_button_refused)
{
	const struct remappr_action_binding direct5 = {.position = 5};
	const struct remappr_action_binding direct6 = {.position = 6};

	SKIP_WITHOUT_COMBOS();
	build(POSITIONS, true);
	zassert_equal(node_engine_check(blob.buf, blob.len, &direct5, 1),
		      REMAPPR_CONFIG_ERR_REFERENCE);
	zassert_ok(node_engine_check(blob.buf, blob.len, &direct6, 1));
}

ZTEST(node_engine, test_combo_miss_replays_native_once)
{
	SKIP_WITHOUT_COMBOS();
	build(POSITIONS, true);
	zassert_ok(node_engine_apply(blob.buf, blob.len));

	node_engine_edge(5, true);
	zassert_equal(native_down[5], 0, "held back while the combo may form");
	k_msleep(60);
	zassert_true(node_engine_poll(), "the combo window fell due");
	zassert_equal(native_down[5], 1, "replayed native exactly once");
	node_engine_edge(5, false);
	zassert_equal(native_up[5], 1);
}

ZTEST(node_engine, test_wait_follows_deadline)
{
	SKIP_WITHOUT_COMBOS();
	build(POSITIONS, true);
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	zassert_equal(node_engine_wait_us(UINT32_MAX), UINT32_MAX, "nothing armed");
	node_engine_edge(5, true);
	zassert_true(node_engine_wait_us(UINT32_MAX) <= 50000U, "wakes for the combo window");
	node_engine_quiesce();
}

ZTEST(node_engine, test_pools_are_the_limits)
{
	const struct remappr_config_pools *p = node_engine_pools();

	zassert_equal(p->cells_cap, CONFIG_REMAPPR_NODE_ENGINE_LAYERS * POSITIONS);
	zassert_equal(p->behaviors_cap, CONFIG_REMAPPR_NODE_ENGINE_CFG_BEHAVIORS);
}

ZTEST_SUITE(node_engine, NULL, NULL, reset, NULL, NULL);
