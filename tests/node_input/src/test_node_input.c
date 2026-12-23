/*
 * The node's input router (app/remappr/src/node/node_input.c): where an event of
 * each devicetree source goes, where one without a device goes, and what a full
 * queue costs. A fake function writes down what reaches it. Each scenario
 * builds another set of routes; a case expects what that set gives.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/input/input.h>
#include <zephyr/irq_offload.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include <remappr/behavior.h>
#include <remappr/slider.h>
#include <remappr/slider_input.h>

#include "node.h"
#include "node_counts.h"
#include "node_input.h"

LOG_MODULE_REGISTER(remappr_devrt, LOG_LEVEL_WRN);

#define DEPTH    NODE_INPUT_DEPTH
#define ENCODERS IS_ENABLED(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
#define SLIDERS  IS_ENABLED(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
#define POINTER  IS_ENABLED(CONFIG_REMAPPR_NODE_INPUT_POINTER)
#define AXES     IS_ENABLED(CONFIG_REMAPPR_NODE_INPUT_AXIS)

static const struct device *const enc_a = DEVICE_DT_GET(DT_NODELABEL(enc_a));
static const struct device *const enc_b = DEVICE_DT_GET(DT_NODELABEL(enc_b));
static const struct device *const fader = DEVICE_DT_GET(DT_NODELABEL(fader));
static const struct device *const stick = DEVICE_DT_GET(DT_NODELABEL(stick));
static const struct device *const buttons = DEVICE_DT_GET(DT_NODELABEL(buttons));
static const struct device *const paw = DEVICE_DT_GET(DT_NODELABEL(paw));

/* ---- the fake function ---------------------------------------------------- */

static const uint16_t codes[] = {INPUT_KEY_A, INPUT_KEY_B, INPUT_KEY_C, INPUT_KEY_D, INPUT_KEY_E};

BUILD_ASSERT(ARRAY_SIZE(codes) == NODE_POSITIONS);

struct got {
	char what; /* k key, e encoder, m motion, s sync, a axis, r remote */
	int32_t a;
	int32_t b;
};

static struct got got[16];
static size_t got_n;
static uint32_t key_time;

static void note(char what, int32_t a, int32_t b)
{
	zassert_true(got_n < ARRAY_SIZE(got));
	got[got_n++] = (struct got){what, a, b};
}

static int position(uint16_t code)
{
	for (size_t i = 0; i < ARRAY_SIZE(codes); i++) {
		if (codes[i] == code) {
			return (int)i;
		}
	}
	return -1;
}

static bool edge(uint16_t pos, bool pressed, uint32_t time_us)
{
	key_time = time_us;
	note('k', pos, pressed);
	return true;
}

/* Which detents the function leaves to the pointer stream: from this one on. */
static int leave_from = INT_MAX;

static bool __maybe_unused encoder(uint8_t index, int32_t dir)
{
	if (leave_from <= 0) {
		return false;
	}
	leave_from--;
	note('e', index, dir);
	return true;
}

REMAPPR_NODE_FN_DEFINE(fake_fn,
	.position = position,
	.edge = edge,
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	.encoder = encoder,
#endif
);

void node_input_motion(uint16_t code, int32_t value)
{
	note('m', code, value);
}

void node_input_sync(void)
{
	note('s', 0, 0);
}

void node_input_axis(const struct device *dev, uint16_t code, int32_t value)
{
	zassert_equal_ptr(dev, stick);
	note('a', code, value);
}

void node_input_remote(const struct node_input_event *ev)
{
	note('r', ev->code, ev->value);
}

/* ---- helpers -------------------------------------------------------------- */

static bool run(void)
{
	got_n = 0U;
	return node_input_run(0U, UINT32_MAX);
}

static void expect(const struct got *want, size_t n)
{
	zassert_equal(got_n, n, "%zu events, not %zu", got_n, n);
	for (size_t i = 0; i < n; i++) {
		zassert_equal(got[i].what, want[i].what, "event %zu is '%c'", i, got[i].what);
		zassert_equal(got[i].a, want[i].a, "event %zu: %d", i, got[i].a);
		zassert_equal(got[i].b, want[i].b, "event %zu: %d", i, got[i].b);
	}
}
#define EXPECT(...)                                                                                \
	expect((const struct got[]){__VA_ARGS__}, ARRAY_SIZE(((const struct got[]){__VA_ARGS__})))

static void before(void *f)
{
	ARG_UNUSED(f);
	(void)run();
	leave_from = INT_MAX;
	atomic_clear(&node_input.drops);
}

ZTEST_SUITE(node_input, NULL, NULL, before, NULL, NULL);

/* ---- routes by source ----------------------------------------------------- */

/* Two REL devices on one node: the encoder's detents and the sensor's motion
 * never meet, though both encoders report the wheel axis. */
ZTEST(node_input, test_rel_sources_stay_apart)
{
	(void)input_report_rel(enc_b, INPUT_REL_WHEEL, 1, true, K_NO_WAIT);
	(void)input_report_rel(paw, INPUT_REL_X, 7, false, K_NO_WAIT);
	(void)input_report_rel(paw, INPUT_REL_Y, -3, true, K_NO_WAIT);
	(void)input_report_rel(enc_a, INPUT_REL_WHEEL, -1, true, K_NO_WAIT);
	(void)run();

	if (ENCODERS && POINTER) {
		EXPECT({'e', 1, REMAPPR_ENCODER_DIR_CW}, {'s'}, {'m', INPUT_REL_X, 7},
		       {'m', INPUT_REL_Y, -3}, {'s'}, {'e', 0, REMAPPR_ENCODER_DIR_CCW}, {'s'});
	} else if (ENCODERS) {
		EXPECT({'e', 1, REMAPPR_ENCODER_DIR_CW}, {'e', 0, REMAPPR_ENCODER_DIR_CCW});
	} else if (POINTER) {
		/* No encoder bindings: an encoder is a wheel. */
		EXPECT({'m', INPUT_REL_WHEEL, 1}, {'s'}, {'m', INPUT_REL_X, 7},
		       {'m', INPUT_REL_Y, -3}, {'s'}, {'m', INPUT_REL_WHEEL, -1}, {'s'});
	} else {
		zassert_equal(got_n, 0U);
	}
	zassert_equal(atomic_get(&node_input.drops), 0);
}

/* One call per detent. An event of several steps is one queue slot where it may
 * scroll, else one per detent. */
ZTEST(node_input, test_one_call_per_detent)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_NODE_INPUT_ENCODER);
	(void)input_report_rel(enc_a, INPUT_REL_WHEEL, -3, true, K_NO_WAIT);
	zassert_equal(k_msgq_num_used_get(&node_input_msgq), POINTER ? 1U : 3U);
	(void)run();
	if (POINTER) {
		EXPECT({'e', 0, REMAPPR_ENCODER_DIR_CCW}, {'e', 0, REMAPPR_ENCODER_DIR_CCW},
		       {'e', 0, REMAPPR_ENCODER_DIR_CCW}, {'s'});
	} else {
		EXPECT({'e', 0, REMAPPR_ENCODER_DIR_CCW}, {'e', 0, REMAPPR_ENCODER_DIR_CCW},
		       {'e', 0, REMAPPR_ENCODER_DIR_CCW});
	}
}

/* The detents the function leaves are motion on the encoder's own axis. */
ZTEST(node_input, test_a_detent_left_alone_is_motion)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_NODE_INPUT_ENCODER);
	leave_from = 1;
	(void)input_report_rel(enc_b, INPUT_REL_HWHEEL, 3, true, K_NO_WAIT);
	(void)run();
	if (POINTER) {
		EXPECT({'e', 1, REMAPPR_ENCODER_DIR_CW}, {'m', INPUT_REL_HWHEEL, 1},
		       {'m', INPUT_REL_HWHEEL, 1}, {'s'});
	} else {
		EXPECT({'e', 1, REMAPPR_ENCODER_DIR_CW});
	}
}

#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
static int slider_to = -1;

static enum remappr_slider_result bind(const struct remappr_slider_move *mv,
				       struct remappr_slider_level *level)
{
	ARG_UNUSED(level);
	zassert_equal(mv->slider, 0);
	slider_to = mv->to;
	return REMAPPR_SLIDER_DONE;
}
#endif

/* Two ABS devices on one node: the slider's service keeps its newest position,
 * the stick's samples queue in order. */
ZTEST(node_input, test_abs_sources_stay_apart)
{
	(void)input_report_abs(fader, REMAPPR_SLIDER_ABS_CODE, 20, true, K_NO_WAIT);
	(void)input_report_abs(stick, INPUT_ABS_X, 1000, true, K_NO_WAIT);
	(void)input_report_abs(fader, REMAPPR_SLIDER_ABS_CODE, 90, true, K_NO_WAIT);
	(void)run();

	if (!AXES) {
		zassert_equal(got_n, 0U);
	} else if (POINTER) {
		EXPECT({'a', INPUT_ABS_X, 1000}, {'s'});
	} else {
		EXPECT({'a', INPUT_ABS_X, 1000});
	}
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	remappr_slider_poll(bind);
	zassert_equal(slider_to, 90);
#endif
}

/* A key is a position on any device, with no device at all too; a code the
 * node does not map takes no slot. */
ZTEST(node_input, test_keys_are_positions)
{
	const struct device *const from[] = {buttons, enc_a, paw, NULL};

	for (size_t i = 0; i < ARRAY_SIZE(from); i++) {
		(void)input_report_key(from[i], INPUT_KEY_C, 1, true, K_NO_WAIT);
		(void)input_report_key(from[i], INPUT_BTN_TOUCH, 1, true, K_NO_WAIT);
		(void)input_report_key(from[i], INPUT_KEY_C, 0, true, K_NO_WAIT);
		zassert_equal(k_msgq_num_used_get(&node_input_msgq), 2U);
		(void)run();
		if (POINTER) {
			EXPECT({'k', 2, 1}, {'s'}, {'k', 2, 0}, {'s'});
		} else {
			EXPECT({'k', 2, 1}, {'k', 2, 0});
		}
	}
	zassert_equal(key_time != 0U, IS_ENABLED(CONFIG_REMAPPR_NODE_KEYBOARD),
		      "a keyboard's key carries its capture time");
}

/* ---- the fallback: no device, by type -------------------------------------- */

ZTEST(node_input, test_no_device_goes_by_type)
{
	(void)input_report_rel(NULL, INPUT_REL_WHEEL, 2, true, K_NO_WAIT);
	(void)input_report_abs(NULL, INPUT_ABS_X, 5, true, K_NO_WAIT);
	(void)input_report_abs(NULL, REMAPPR_SLIDER_ABS_CODE, 5, true, K_NO_WAIT);
	(void)run();
	if (POINTER) {
		/* Pointer motion, never an encoder: there is none to name. */
		EXPECT({'m', INPUT_REL_WHEEL, 2}, {'s'});
	} else {
		zassert_equal(got_n, 0U);
	}
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	slider_to = -1;
	remappr_slider_poll(bind);
	zassert_equal(slider_to, -1, "no slider moved");
#endif
}

/* ---- the queue ------------------------------------------------------------ */

ZTEST(node_input, test_full_queue_owes_the_release)
{
	for (size_t i = 0; i < DEPTH; i++) {
		(void)input_report_key(NULL, codes[i], 1, false, K_NO_WAIT);
	}
	(void)input_report_key(NULL, codes[4], 1, false, K_NO_WAIT); /* lost, counted */
	(void)input_report_key(NULL, codes[1], 0, false, K_NO_WAIT); /* owed */
	zassert_equal(atomic_get(&node_input.drops), 1);

	zassert_true(run(), "a release was owed");
	EXPECT({'k', 0, 1}, {'k', 1, 1}, {'k', 2, 1}, {'k', 3, 1}, {'k', 1, 0});
	zassert_false(run(), "paid once");
	zassert_equal(got_n, 0U);
}

ZTEST(node_input, test_max_events_per_pass)
{
	for (size_t i = 0; i < 3; i++) {
		(void)input_report_key(NULL, codes[i], 1, false, K_NO_WAIT);
	}
	got_n = 0U;
	(void)node_input_run(0U, 2U);
	EXPECT({'k', 0, 1}, {'k', 1, 1});
	(void)run();
	EXPECT({'k', 2, 1});
}

static void report_all(const void *arg)
{
	ARG_UNUSED(arg);
	for (size_t i = 0; i < DEPTH + 2; i++) {
		(void)input_report_key(NULL, codes[0], (i % 2) == 0, false, K_NO_WAIT);
	}
}

/* A driver may report from an interrupt, with the queue full too. */
ZTEST(node_input, test_from_an_interrupt)
{
	irq_offload(report_all, NULL);
	zassert_equal(k_msgq_num_used_get(&node_input_msgq), DEPTH);
	zassert_true(run());
	EXPECT({'k', 0, 1}, {'k', 0, 0}, {'k', 0, 1}, {'k', 0, 0}, {'k', 0, 0});
}

/* A cluster member's event, queued by the function next to the node's own. */
ZTEST(node_input, test_remote_events_pass_through)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_NODE_INPUT_REMOTE);

	const struct node_input_event ev = {
		.route = NODE_INPUT_REMOTE, .code = 0xC001, .value = 1};

	zassert_ok(k_msgq_put(&node_input_msgq, &ev, K_NO_WAIT));
	(void)run();
	EXPECT({'r', 0xC001, 1});
}
