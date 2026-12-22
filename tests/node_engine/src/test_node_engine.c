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
#include <remappr/function.h>
#include <remappr/mouse.h>

#include "blob_builder.h"
#include "engine/node_engine.h"
#include "node_action.h"
#include "node_counts.h"

#define POSITIONS NODE_POSITIONS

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

/* No device runtime here: node_sinks.c's own verbs are tests/node_safe_mode's. */
bool remappr_device_runtime_system_action(uint8_t action)
{
	ARG_UNUSED(action);
	return false;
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

	node_engine_edge(3, true, 0U); /* transparent: native */
	node_engine_edge(3, false, 0U);
	zassert_equal(native_down[3], 1);
	zassert_equal(native_up[3], 1);

	node_engine_edge(0, true, 0U); /* &mouse KEY middle */
	zassert_equal(mouse_edges, 1);
	zassert_true(mouse_pressed);
	zassert_equal(mouse_code, REMAPPR_MBTN_MIDDLE);
	node_engine_edge(0, false, 0U);
	zassert_equal(mouse_edges, 2);
	zassert_false(mouse_pressed);

	node_engine_edge(1, true, 0U); /* &block: consumed, never native */
	node_engine_edge(1, false, 0U);
	zassert_equal(native_down[1] + native_up[1], 0);
	zassert_equal(native_down[0] + native_up[0], 0, "a bound button is not native");
}

ZTEST(node_engine, test_new_config_releases_held_native_once)
{
	build(POSITIONS, false);
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	node_engine_edge(4, true, 0U);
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

	node_engine_edge(0, true, 0U);
	zassert_equal(mouse_edges, 1, "the running keymap still plays");
	node_engine_edge(0, false, 0U);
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

	node_engine_edge(5, true, 0U);
	zassert_equal(native_down[5], 0, "held back while the combo may form");
	k_msleep(60);
	zassert_true(node_engine_poll(), "the combo window fell due");
	zassert_equal(native_down[5], 1, "replayed native exactly once");
	node_engine_edge(5, false, 0U);
	zassert_equal(native_up[5], 1);
}

ZTEST(node_engine, test_wait_follows_deadline)
{
	SKIP_WITHOUT_COMBOS();
	build(POSITIONS, true);
	zassert_ok(node_engine_apply(blob.buf, blob.len));
	zassert_equal(node_engine_wait_us(UINT32_MAX), UINT32_MAX, "nothing armed");
	node_engine_edge(5, true, 0U);
	zassert_true(node_engine_wait_us(UINT32_MAX) <= 50000U, "wakes for the combo window");
	node_engine_quiesce();
}

ZTEST(node_engine, test_pools_are_the_limits)
{
	const struct remappr_config_pools *p = node_engine_pools();

	zassert_equal(p->cells_cap, CONFIG_REMAPPR_NODE_ENGINE_LAYERS * POSITIONS);
	zassert_equal(p->behaviors_cap, CONFIG_REMAPPR_NODE_ENGINE_CFG_BEHAVIORS);
}

/* ---- direct actions (node_action.h) ---------------------------------------- */

static int routed;
static uint16_t routed_pos;

static bool take(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(d);
	routed++;
	routed_pos = pos;
	return true;
}

static bool key_only(uint16_t pos, const struct remappr_output_descriptor *d)
{
	return d->u.pointer.op == REMAPPR_MOUSE_KEY && take(pos, d);
}

/* An action runs only where the image allows it AND the node has a route. Any
 * other is refused on both edges, so the button stays native, not dead. */
ZTEST(node_engine, test_action_without_a_route_is_refused)
{
	static const struct remappr_action_caps caps = {
		.functions = REMAPPR_FN_KBD | REMAPPR_FN_CONSUMER | REMAPPR_FN_POINTER,
		.services = BIT(REMAPPR_ACT_OUTPUT) | BIT(REMAPPR_ACT_LIGHTING),
	};
	static const node_route_fn routes[] = {
		[REMAPPR_ACT_CONSUMER] = take,
		[REMAPPR_ACT_POINTER] = key_only,
		[REMAPPR_ACT_DEVICE] = take,
	};
	const struct remappr_lighting_event light = {.action = REMAPPR_LIGHT_TOGGLE};
	const struct {
		struct remappr_action a;
		bool runs;
	} rows[] = {
		{remappr_action_consumer(0x00E9), true},
		{remappr_action_pointer(REMAPPR_MOUSE_KEY, REMAPPR_MBTN_LEFT, 0), true},
		{remappr_action_pointer(REMAPPR_MOUSE_SCROLL, REMAPPR_MDIR_UP, 0), false},
		{remappr_action_keyboard(0x04, 0), false},       /* hole in the table */
		{remappr_action_output(REMAPPR_OUT_USB, 0), false},
		{remappr_action_lighting(&light), false},
		{remappr_action_device(REMAPPR_DEV_DPI_CYCLE, 0), false}, /* routed, not allowed */
		{remappr_action_gamepad_button(1), false},       /* past the table */
	};

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		for (int edge = 1; edge >= 0; edge--) {
			routed = 0;
			zassert_equal(node_action_run(REMAPPR_PERSONALITY_MOUSE_NODE, &caps, routes,
						      ARRAY_SIZE(routes), &rows[i].a, 6, edge != 0),
				      rows[i].runs, "row %zu edge %d", i, edge);
			zassert_equal(routed, rows[i].runs ? 1 : 0, "row %zu", i);
		}
	}
	zassert_equal(routed_pos, 6);

	/* A button disabled on purpose is taken, and does nothing. */
	const struct remappr_action none = {.kind = REMAPPR_ACT_NONE};

	routed = 0;
	zassert_true(node_action_run(REMAPPR_PERSONALITY_MOUSE_NODE, &caps, routes,
				     ARRAY_SIZE(routes), &none, 0, true));
	zassert_equal(routed, 0);
}

ZTEST_SUITE(node_engine, NULL, NULL, reset, NULL, NULL);
