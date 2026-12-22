/*
 * The engine's encoder and slider bindings, its position count and the time of
 * an edge (app/remappr/src/node/engine). Every binding here is a &mouse button,
 * so the presses the sink sees say which binding ran.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/behavior.h>
#include <remappr/config_blob.h>

#include "blob_builder.h"
#include "engine/node_engine.h"
#include "node_counts.h"

#define LAYERS  2
#define TERM_MS 200
#define LAST    (NODE_POSITIONS - 1)
#define NONE    REMAPPR_ENCODER_BH_NONE

/* The behaviors of every config here. */
enum {
	B_TRANS,
	B_LEFT,
	B_RIGHT,
	B_MIDDLE,
	B_MB4,
	B_LAYER1,    /* momentary layer 1 */
	B_LAYERTAP1, /* layer 1 while held, else a key */
	B_BLOCK,
	B_COUNT,
};

static uint8_t pressed_codes[32];
static size_t presses;
static size_t releases;
static int native_edges;
static struct bb blob;

static void on_native(uint16_t pos, bool pressed)
{
	ARG_UNUSED(pos);
	ARG_UNUSED(pressed);
	native_edges++;
}

static void on_mouse(void *user, enum remappr_mouse_op op, uint8_t code, bool pressed)
{
	ARG_UNUSED(user);
	zassert_equal(op, REMAPPR_MOUSE_KEY);
	if (!pressed) {
		releases++;
		return;
	}
	zassert_true(presses < ARRAY_SIZE(pressed_codes));
	pressed_codes[presses++] = code;
}

static void reset(void *f)
{
	ARG_UNUSED(f);
	presses = 0;
	releases = 0;
	native_edges = 0;
	node_engine_init(&(const struct node_engine_desc){
		.positions = NODE_POSITIONS, .native = on_native, .mouse = on_mouse,
	});
}

/* Position 0 is momentary layer 1, position 1 the layer-tap, the last one the
 * left button on layer 0 and the right one on layer 1. */
static void begin(void)
{
	static const uint8_t buttons[] = {REMAPPR_MBTN_LEFT, REMAPPR_MBTN_RIGHT,
					  REMAPPR_MBTN_MIDDLE, REMAPPR_MBTN_MB4};
	uint16_t idx[LAYERS * NODE_POSITIONS] = {0};

	idx[0] = B_LAYER1;
	idx[1] = B_LAYERTAP1;
	idx[LAST] = B_LEFT;
	idx[NODE_POSITIONS + LAST] = B_RIGHT;
	bb_init(&blob);
	bb_layer(&blob, LAYERS, NODE_POSITIONS, TERM_MS, 0);
	bb_behaviors_begin(&blob, B_COUNT);
	bb_behavior(&blob, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++) {
		bb_behavior(&blob, REMAPPR_BH_MOUSE, 0, 0, REMAPPR_MOUSE_KEY, buttons[i], 0, 0, 0);
	}
	bb_behavior(&blob, REMAPPR_BH_MOMENTARY, 0, 0, 0, 1, 0, 0, 0);
	bb_behavior(&blob, REMAPPR_BH_LAYER_TAP, 0, 0, 0x04, 1, 0, 0, 0);
	bb_behavior(&blob, REMAPPR_BH_NONE, 0, 0, 0, 0, 0, 0, 0);
	bb_behaviors_end(&blob);
	bb_bindings(&blob, idx, ARRAY_SIZE(idx));
}

static int check(void)
{
	const int rc = node_engine_check(blob.buf, blob.len, NULL, 0);

	return (rc != REMAPPR_CONFIG_OK) ? rc : node_engine_check_push(blob.buf, blob.len);
}

static void finish(uint16_t tables)
{
	bb_finalize(&blob, 1, 1, tables);
}

static void load(void)
{
	zassert_ok(check());
	zassert_ok(node_engine_apply(blob.buf, blob.len));
}

#define EXPECT(...)                                                                                \
	do {                                                                                       \
		const uint8_t want[] = {__VA_ARGS__};                                              \
		zassert_equal(presses, ARRAY_SIZE(want), "%zu presses", presses);                  \
		zassert_mem_equal(pressed_codes, want, sizeof(want));                              \
	} while (0)

static void one_encoder_entry(uint8_t index)
{
	begin();
	bb_encoders_begin(&blob, 1);
	bb_encoder(&blob, index, REMAPPR_ENCODER_ANY_LAYER, B_LEFT, B_RIGHT, NONE);
	bb_encoders_end(&blob);
	finish(4);
}

static void one_slider_entry(uint8_t slider)
{
	const uint8_t level[6] = {slider, REMAPPR_SLIDER_ANY_LAYER, REMAPPR_SLIDER_KIND_LEVEL,
				  REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 100};

	begin();
	bb_sliders_begin(&blob, 1);
	bb_slider(&blob, level, REMAPPR_SLIDER_BH_NONE, REMAPPR_SLIDER_BH_NONE);
	bb_sliders_end(&blob);
	finish(4);
}

/* ---- encoders ---------------------------------------------------------------- */

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
/* Encoder 0: left / right on layer 0, middle / none on layer 1. Encoder 1: MB4
 * both ways on any layer. */
static void load_encoders(void)
{
	begin();
	bb_encoders_begin(&blob, 3);
	bb_encoder(&blob, 0, 0, B_LEFT, B_RIGHT, NONE);
	bb_encoder(&blob, 0, 1, B_MIDDLE, NONE, NONE);
	bb_encoder(&blob, 1, REMAPPR_ENCODER_ANY_LAYER, B_MB4, B_MB4, NONE);
	bb_encoders_end(&blob);
	finish(4);
	load();
}

ZTEST(node_inputs, test_encoder_follows_the_layer)
{
	load_encoders();
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CCW);
	/* The layer key and the detent in one pass: the key counts. */
	node_engine_edge(0, true, 0U);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CCW); /* nothing bound */
	node_engine_edge(0, false, 0U);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW);
	EXPECT(REMAPPR_MBTN_LEFT, REMAPPR_MBTN_RIGHT, REMAPPR_MBTN_MIDDLE, REMAPPR_MBTN_LEFT);
	zassert_equal(releases, presses, "each detent is a whole tap");
}

/* The caller runs the native control only where no entry owns the encoder, or
 * where it says &pass, and never through the buttons' native callback. */
ZTEST(node_inputs, test_encoder_says_who_takes_the_detent)
{
	zassert_false(node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW), "no keymap");
	begin();
	bb_encoders_begin(&blob, 2);
	bb_encoder(&blob, 0, 0, B_LEFT, NONE, NONE);
	bb_encoder(&blob, 0, 1, B_TRANS, B_BLOCK, NONE);
	bb_encoders_end(&blob);
	finish(4);
	load();
	zassert_true(node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW));
	zassert_true(node_engine_encoder(0, REMAPPR_ENCODER_DIR_CCW), "owned, bound to nothing");
	zassert_false(node_engine_encoder(1, REMAPPR_ENCODER_DIR_CW), "no entry");
	node_engine_edge(0, true, 0U);
	zassert_false(node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW), "&pass");
	zassert_true(node_engine_encoder(0, REMAPPR_ENCODER_DIR_CCW), "&block");
	node_engine_edge(0, false, 0U);
	EXPECT(REMAPPR_MBTN_LEFT);
	zassert_equal(native_edges, 0);
}

ZTEST(node_inputs, test_two_encoders)
{
	load_encoders();
	node_engine_encoder(1, REMAPPR_ENCODER_DIR_CCW);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW);
	node_engine_encoder(1, REMAPPR_ENCODER_DIR_CW);
	node_engine_encoder(2, REMAPPR_ENCODER_DIR_CW); /* not there */
	EXPECT(REMAPPR_MBTN_MB4, REMAPPR_MBTN_LEFT, REMAPPR_MBTN_MB4);
}

/* A layer-tap whose term ran out while the loop slept is a hold by the time the
 * encoder turns, though nothing polled the engine since. */
ZTEST(node_inputs, test_due_hold_counts_before_a_detent)
{
	load_encoders();
	node_engine_edge(1, true, 0U);
	k_msleep(TERM_MS + 20);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW);
	EXPECT(REMAPPR_MBTN_MIDDLE);
	node_engine_edge(1, false, 0U);
}

ZTEST(node_inputs, test_encoder_swap_while_held)
{
	load_encoders();
	node_engine_edge(LAST, true, 0U); /* left, held */
	node_engine_edge(0, true, 0U);    /* layer 1, held */
	zassert_equal(node_engine_layer(), 1);

	one_encoder_entry(1);
	load();
	zassert_equal(releases, 1, "the swap released the button");
	zassert_equal(node_engine_layer(), 0);
	node_engine_encoder(0, REMAPPR_ENCODER_DIR_CW); /* no longer bound */
	node_engine_encoder(1, REMAPPR_ENCODER_DIR_CCW);
	node_engine_edge(0, false, 0U);
	node_engine_edge(LAST, false, 0U);
	EXPECT(REMAPPR_MBTN_LEFT, REMAPPR_MBTN_RIGHT);
	zassert_equal(releases, 2, "a late release does nothing");

	zassert_ok(node_engine_apply(NULL, 0));
	node_engine_encoder(1, REMAPPR_ENCODER_DIR_CW);
	zassert_equal(presses, 2, "no keymap, no binding");
}

ZTEST(node_inputs, test_encoder_the_node_lacks_is_refused)
{
	one_encoder_entry(NODE_ENCODERS - 1);
	zassert_ok(check());
	one_encoder_entry(NODE_ENCODERS);
	zassert_equal(node_engine_check(blob.buf, blob.len, NULL, 0), REMAPPR_CONFIG_ERR_REFERENCE);
}
#endif

/* ---- sliders ----------------------------------------------------------------- */

#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
ZTEST(node_inputs, test_slider_steps_and_level)
{
	const uint8_t steps[6] = {0, 0, REMAPPR_SLIDER_KIND_STEPS, 10, 0, 0};
	const uint8_t level[6] = {0, 1, REMAPPR_SLIDER_KIND_LEVEL,
				  REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 100};
	struct remappr_slider_level out = {0};

	begin();
	bb_sliders_begin(&blob, 2);
	bb_slider(&blob, steps, B_LEFT, B_RIGHT);
	bb_slider(&blob, level, REMAPPR_SLIDER_BH_NONE, REMAPPR_SLIDER_BH_NONE);
	bb_sliders_end(&blob);
	finish(4);
	load();

	const struct remappr_slider_move up = {.slider = 0, .from = 0, .to = 51};
	const struct remappr_slider_move down = {.slider = 0, .from = 51, .to = 26};
	const struct remappr_slider_move top = {.slider = 0, .from = 26, .to = 255};
	const struct remappr_slider_move other = {.slider = 1, .from = 0, .to = 255};

	zassert_equal(node_engine_slider(&up, &out), REMAPPR_SLIDER_DONE);
	zassert_equal(node_engine_slider(&down, &out), REMAPPR_SLIDER_DONE);
	EXPECT(REMAPPR_MBTN_LEFT, REMAPPR_MBTN_LEFT, REMAPPR_MBTN_RIGHT);
	zassert_equal(releases, presses);

	node_engine_edge(0, true, 0U); /* layer 1: a level */
	zassert_equal(node_engine_slider(&top, &out), REMAPPR_SLIDER_LEVEL);
	zassert_equal(out.target, REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS);
	zassert_equal(out.value, 100);
	node_engine_edge(0, false, 0U);

	zassert_equal(node_engine_slider(&other, &out), REMAPPR_SLIDER_UNBOUND,
		      "its devicetree function applies");
	zassert_ok(node_engine_apply(NULL, 0));
	zassert_equal(node_engine_slider(&up, &out), REMAPPR_SLIDER_UNBOUND);
	zassert_equal(presses, 3);
}

ZTEST(node_inputs, test_slider_the_node_lacks_is_refused)
{
	one_slider_entry(NODE_SLIDERS - 1);
	zassert_ok(check());
	one_slider_entry(NODE_SLIDERS);
	zassert_equal(node_engine_check(blob.buf, blob.len, NULL, 0), REMAPPR_CONFIG_ERR_REFERENCE);
}
#endif

/* ---- the gate and the limits -------------------------------------------------- */

ZTEST(node_inputs, test_unbuilt_bindings_are_refused)
{
	one_encoder_entry(0);
	zassert_equal(check(), IS_ENABLED(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
				       ? REMAPPR_CONFIG_OK
				       : REMAPPR_CONFIG_ERR_REFERENCE);
	one_slider_entry(0);
	zassert_equal(check(), IS_ENABLED(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
				       ? REMAPPR_CONFIG_OK
				       : REMAPPR_CONFIG_ERR_REFERENCE);
}

/* The engine idles without a keymap, so a host may not push bindings alone. A
 * stored config like that keeps loading. */
ZTEST(node_inputs, test_bindings_without_a_keymap_are_refused_at_push)
{
	bb_init(&blob);
	bb_encoders_begin(&blob, 1);
	bb_encoder(&blob, 0, REMAPPR_ENCODER_ANY_LAYER, NONE, NONE, NONE);
	bb_encoders_end(&blob);
	finish(1);
	zassert_ok(node_engine_check(blob.buf, blob.len, NULL, 0));
	zassert_equal(node_engine_check_push(blob.buf, blob.len), REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST(node_inputs, test_limits_follow_the_node)
{
	const struct remappr_config_pools *p = node_engine_pools();
	const uint8_t per_input = CONFIG_REMAPPR_NODE_ENGINE_LAYERS + 1;

	zassert_equal(p->cells_cap, CONFIG_REMAPPR_NODE_ENGINE_LAYERS * NODE_POSITIONS);
	zassert_equal(p->encoders_cap, IS_ENABLED(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
					       ? NODE_ENCODERS * per_input
					       : 0);
	zassert_equal(p->sliders_cap, IS_ENABLED(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
					      ? NODE_SLIDERS * per_input
					      : 0);
}

/* ---- positions and time -------------------------------------------------------- */

ZTEST(node_inputs, test_last_position)
{
	begin();
	finish(3);
	load();
	zassert_true(node_engine_owns(LAST));
	zassert_false(node_engine_owns(NODE_POSITIONS));
	node_engine_edge(LAST, true, 0U);
	node_engine_edge(LAST, false, 0U);
	node_engine_edge(0, true, 0U);
	node_engine_edge(LAST, true, 0U);
	node_engine_edge(LAST, false, 0U);
	node_engine_edge(0, false, 0U);
	EXPECT(REMAPPR_MBTN_LEFT, REMAPPR_MBTN_RIGHT);
	zassert_equal(native_edges, 0);
}

static uint32_t uptime_us(void)
{
	return k_ticks_to_us_floor32(k_uptime_ticks());
}

/* A tap that waited in the queue past its term is still a tap: its own times
 * decide, not when the loop got to it. */
ZTEST(node_inputs, test_edge_keeps_its_capture_time)
{
	begin();
	finish(3);
	load();
	k_msleep(1);

	const uint32_t down = uptime_us();

	k_msleep(TERM_MS * 2);
	node_engine_edge(1, true, down);
	zassert_equal(node_engine_layer(), 0);
	node_engine_edge(1, false, down + 50U * USEC_PER_MSEC);
	(void)node_engine_poll();
	zassert_equal(node_engine_layer(), 0, "released inside its term");

	/* Still down: the poll turns it into a hold at once. */
	node_engine_edge(1, true, down + 100U * USEC_PER_MSEC);
	zassert_equal(node_engine_layer(), 0);
	zassert_equal(node_engine_wait_us(UINT32_MAX), 0U);
	zassert_true(node_engine_poll());
	zassert_equal(node_engine_layer(), 1);
	node_engine_edge(1, false, 0U);
	zassert_equal(node_engine_layer(), 0);
}

ZTEST_SUITE(node_inputs, NULL, NULL, reset, NULL, NULL);
