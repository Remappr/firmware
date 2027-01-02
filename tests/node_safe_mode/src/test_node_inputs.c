/*
 * Encoders and sliders on a real mouse and joystick node
 * (app/remappr/src/node): an encoder the config leaves alone is the mouse's
 * wheel, reported as before it could be bound (wheel_golden.h was recorded
 * then); one it binds runs its binding instead. Every report the host gets is a
 * line of text with its time since mark().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/input/input.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/board_caps.h>
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/device_config.h>
#include <remappr/hid_report.h>
#include <remappr/host_link.h>
#include <remappr/joystick.h>
#include <remappr/rgb_led.h>
#include <remappr/safe_mode.h>

#include "engine/node_engine.h"
#include "node_counts.h"
#include "node_run.h"
#include "node_safe_mode.h"
#include "wheel_golden.h"

#define MOUSE IS_ENABLED(CONFIG_REMAPPR_NODE_MOUSE)

#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#define PERSONALITY REMAPPR_PERSONALITY_MOUSE_NODE
#define BTN_NATIVE  INPUT_BTN_LEFT
#define BTN_LAYER1  INPUT_BTN_RIGHT
#define BTN_HOLD1   INPUT_BTN_MIDDLE
#define DEPTH       CONFIG_REMAPPR_MOUSE_EVENT_QUEUE_DEPTH
#else
#define PERSONALITY REMAPPR_PERSONALITY_JOYSTICK_NODE
#define BTN_NATIVE  INPUT_BTN_SOUTH
#define BTN_LAYER1  INPUT_BTN_EAST
#define BTN_HOLD1   INPUT_BTN_NORTH
#define DEPTH       CONFIG_REMAPPR_JOYSTICK_EVENT_QUEUE_DEPTH
#endif

static const struct device *const wheel = DEVICE_DT_GET(DT_NODELABEL(enc_wheel));
static const struct device *const hwheel = DEVICE_DT_GET(DT_NODELABEL(enc_hwheel));
static const struct device *const adc = DEVICE_DT_GET(DT_NODELABEL(adc_slider));

/* ---- the host --------------------------------------------------------------- */

static char got[8192];
static size_t got_len;
static int64_t origin;

static void mark(void)
{
	got_len = 0U;
	got[0] = '\0';
	origin = k_uptime_get();
}

static void line(const char *fmt, ...)
{
	va_list ap;

	got_len += snprintf(&got[got_len], sizeof(got) - got_len, "%lld ",
			    (long long)(k_uptime_get() - origin));
	va_start(ap, fmt);
	got_len += vsnprintf(&got[got_len], sizeof(got) - got_len, fmt, ap);
	va_end(ap);
	zassert_true(got_len < sizeof(got));
}

static void expect_text(const char *want, int at)
{
	if (strcmp(got, want) != 0) {
		printf("---- got (line %d)\n%s---- wanted\n%s----\n", at, got, want);
		ztest_test_fail();
	}
}
#define EXPECT(want) expect_text(want, __LINE__)

void remappr_host_link_register_builtins(void)
{
}

const struct remappr_hid_sink *remappr_host_link_active(void)
{
	return NULL;
}

/* This host takes every report. */
bool remappr_host_link_replay_due(void)
{
	return false;
}

bool remappr_host_link_replay_pending(void)
{
	return false;
}

/* k: the keys held, by usage. */
int remappr_host_link_submit(const struct remappr_kbd_state *s)
{
	char keys[64] = "";
	size_t n = 0U;

	for (unsigned int u = 0U; u < REMAPPR_KBD_BITMAP_BYTES * 8U && n < 48U; u++) {
		if ((s->bitmap[u / 8U] & BIT(u % 8U)) != 0U) {
			n += snprintf(&keys[n], sizeof(keys) - n, " %02x", u);
		}
	}
	line("k%s\n", keys);
	return 0;
}

void remappr_host_link_consumer(uint16_t usage)
{
	line("c %x\n", usage);
}

/* m: buttons, x, y, wheel, horizontal wheel. */
void remappr_host_link_mouse(const struct remappr_radio_mouse *m)
{
	line("m %x %d %d %d %d\n", m->buttons, m->dx, m->dy, m->wheel, m->hwheel);
}

/* g: buttons. */
int remappr_host_link_gamepad(const uint8_t *report)
{
	line("g %x\n", sys_get_le32(report));
	return 0;
}

/* ---- the lights a slider sets ------------------------------------------------- */

static int strip_update(const struct device *dev, struct led_rgb *p, size_t n)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(p);
	ARG_UNUSED(n);
	return 0;
}

static size_t strip_length(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 8;
}

static DEVICE_API(led_strip, strip_api) = {
	.update_rgb = strip_update,
	.length = strip_length,
};

DEVICE_DT_DEFINE(DT_NODELABEL(count_strip), NULL, NULL, NULL, NULL, POST_KERNEL,
		 CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &strip_api);

static uint8_t brightness(void)
{
	struct remappr_rgb_sync s = {0};

	zassert_true(remappr_rgb_led_current(&s));
	return s.val;
}

/* ---- the user --------------------------------------------------------------- */

/* The ztest thread is cooperative: what it does between two waits reaches the
 * node's loop as one burst. */
static void turn(const struct device *enc, int32_t steps)
{
	(void)input_report_rel(enc, (enc == wheel) ? INPUT_REL_WHEEL : INPUT_REL_HWHEEL, steps,
			       true, K_NO_WAIT);
}

static void move(int32_t dx, int32_t dy)
{
	(void)input_report_rel(NULL, INPUT_REL_X, dx, false, K_NO_WAIT);
	(void)input_report_rel(NULL, INPUT_REL_Y, dy, true, K_NO_WAIT);
}

static void button(uint16_t code, bool pressed)
{
	(void)input_report_key(NULL, code, pressed ? 1 : 0, true, K_NO_WAIT);
}

static void wait(void)
{
	k_msleep(20);
}

/* Put the slider's wiper at @p pos of 255. */
static void slide(uint32_t pos)
{
	zassert_ok(adc_emul_const_value_set(adc, 0, (pos * 3300U + 254U) / 255U));
	k_msleep(40);
}

/* ---- configs --------------------------------------------------------------- */

enum {
	B_PASS,
	B_A,
	B_B,
	B_CLICK,
	B_LAYER1,
	B_HOLD1,
	B_LOCK1,
	B_COUNT,
	NONE = REMAPPR_ENCODER_BH_NONE,
};
#define ANY REMAPPR_ENCODER_ANY_LAYER

struct enc {
	uint8_t index;
	uint8_t layer;
	uint16_t cw;
	uint16_t ccw;
};

static struct bb b;
static uint32_t version;

static void begin(void)
{
	bb_init(&b);
	bb_personality(&b, PERSONALITY);
}

/* Button 1 is momentary layer 1, button 2 layer 1 while held; the rest native. */
static void put_keymap(void)
{
	uint16_t idx[2 * NODE_POSITIONS] = {[1] = B_LAYER1, [2] = B_HOLD1};

	bb_layer(&b, 2, NODE_POSITIONS, 200, 0);
	bb_behaviors_begin(&b, B_COUNT);
	bb_behavior(&b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x05, 0, 0, 0, 0);
	if (MOUSE) {
		bb_behavior(&b, REMAPPR_BH_MOUSE, 0, 0, REMAPPR_MOUSE_KEY, REMAPPR_MBTN_MB4, 0, 0,
			    0);
	} else {
		bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, 0x06, 0, 0, 0, 0);
	}
	bb_behavior(&b, REMAPPR_BH_MOMENTARY, 0, 0, 0, 1, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_LAYER_TAP, 0, 0, 0x07, 1, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_TOGGLE_LAYER, 0, 0, 0, 1, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, ARRAY_SIZE(idx));
}

static void put_encoders(const struct enc *e, uint16_t n)
{
	bb_encoders_begin(&b, n);
	for (uint16_t i = 0; i < n; i++) {
		bb_encoder(&b, e[i].index, e[i].layer, e[i].cw, e[i].ccw, NONE);
	}
	bb_encoders_end(&b);
}

/* Slider @p slider: ten steps on layer 0, the brightness 0..100 on layer 1. */
static void put_slider(uint8_t slider)
{
	const uint8_t steps[6] = {slider, 0, REMAPPR_SLIDER_KIND_STEPS, 10, 0, 0};
	const uint8_t level[6] = {slider, 1, REMAPPR_SLIDER_KIND_LEVEL,
				  REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 100};

	bb_sliders_begin(&b, 2);
	bb_slider(&b, steps, B_A, B_B);
	bb_slider(&b, level, REMAPPR_SLIDER_BH_NONE, REMAPPR_SLIDER_BH_NONE);
	bb_sliders_end(&b);
}

static uint8_t push(void)
{
	node_blob_end(&b, ++version);

	const uint8_t status = node_push(&b);

	mark();
	return status;
}

/* A rate the node keeps over resets; 8000 is no pacing at all. */
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
static void set_rate(uint16_t hz)
{
	uint8_t arg[2];

	sys_put_le16(hz, arg);
	zassert_equal(node_control(REMAPPR_CMD_SET_REPORT_RATE, arg, sizeof(arg)), REMAPPR_CTRL_OK);
	mark();
}
#endif

static void bind_encoders(const struct enc *e, uint16_t n)
{
	begin();
	put_keymap();
	put_encoders(e, n);
	zassert_equal(push(), REMAPPR_CTRL_OK);
}
#define BIND(...)                                                                                  \
	bind_encoders((const struct enc[]){__VA_ARGS__},                                           \
		      ARRAY_SIZE(((const struct enc[]){__VA_ARGS__})))

/* ---- the first boot ----------------------------------------------------------- */

static const struct enc stored[] = {{0, ANY, B_A, B_B}};

/* The store gate reads this one before the node's first boot is done, which no
 * later boot here repeats (static state stays). */
static void *first_boot(void)
{
	begin();
	put_keymap();
	put_encoders(stored, ARRAY_SIZE(stored));
	put_slider(0);
	node_blob_end(&b, ++version);
	node_store(&b, PERSONALITY);
	node_boot_for(GOOD_MS);
	zassert_true(remappr_device_config_active(NULL), "the first boot keeps the config");
	slide(0);
	mark();
	turn(wheel, 1);
	wait();
	EXPECT("0 k 04\n0 k\n");
	mark();
	slide(26); /* one of ten steps up */
	zassert_not_null(strstr(got, " k 04\n"));
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	node_power_lost();
	node_boot_for(GOOD_MS);
	zassert_false(node_recovery());
	slide(0);
	begin();
	zassert_equal(push(), REMAPPR_CTRL_OK); /* no keymap */
	wait();
	mark();
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	set_rate(8000);
#endif
}

/* ---- an encoder the config leaves alone ---------------------------------------- */

static void script(void)
{
	mark();
	turn(wheel, 1);
	wait();
	turn(wheel, -1);
	wait();
	turn(wheel, 3); /* more than one step in one event */
	wait();
	turn(wheel, -5);
	wait();
	turn(hwheel, 1);
	wait();
	turn(hwheel, -2);
	wait();
	turn(wheel, 300); /* past the report's range */
	wait();
	/* Motion, both wheels and a click in one burst. */
	move(5, -3);
	turn(wheel, 1);
	button(BTN_NATIVE, true);
	turn(hwheel, -1);
	turn(wheel, 2);
	button(BTN_NATIVE, false);
	move(1, 1);
	wait();
	/* A sample left open by the sensor ends with the wheel's. */
	(void)input_report_rel(NULL, INPUT_REL_X, 7, false, K_NO_WAIT);
	turn(wheel, 2);
	wait();
	/* A full queue: whole events are lost, each of any number of steps. */
	for (int i = 0; i < DEPTH - 2; i++) {
		turn(wheel, 1);
	}
	turn(wheel, 4);
	turn(hwheel, 3);
	turn(wheel, 7);
	button(BTN_NATIVE, true);
	button(BTN_NATIVE, false);
	wait();
	button(BTN_NATIVE, true);
	wait();
	button(BTN_NATIVE, false);
	wait();
}

static void check_unassigned(const char *mouse_golden)
{
	script();
	EXPECT(MOUSE ? mouse_golden : JOYSTICK_GOLDEN);
}

ZTEST(node_inputs, test_unassigned_without_a_keymap)
{
	check_unassigned(WHEEL_GOLDEN);
}

ZTEST(node_inputs, test_unassigned_with_a_keymap)
{
	begin();
	put_keymap();
	zassert_equal(push(), REMAPPR_CTRL_OK);
	check_unassigned(WHEEL_GOLDEN);
}

ZTEST(node_inputs, test_unassigned_in_recovery)
{
	zassert_ok(remappr_safe_mode_force_recovery(remappr_safe_mode_retained_backend()));
	node_boot_for(GOOD_MS);
	zassert_true(node_recovery());
	check_unassigned(WHEEL_GOLDEN);
}

/* Only a mouse has scroll settings and a report rate. */
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
static void put_scroll_settings(void)
{
	static const uint8_t map[8] = {0, 1, 2, 3, 4, 5, 6, 7};

	bb_mouse_v2(&b, 0U, REMAPPR_MOUSE_FLAG_INVERT_WHEEL, NULL, 0U, 2U, map);
}

ZTEST(node_inputs, test_unassigned_keeps_the_scroll_settings)
{
	begin();
	put_scroll_settings();
	zassert_equal(push(), REMAPPR_CTRL_OK);
	check_unassigned(WHEEL_SETTINGS_GOLDEN);
}

ZTEST(node_inputs, test_unassigned_at_a_set_rate)
{
	set_rate(125);
	check_unassigned(WHEEL_125HZ_GOLDEN);
}
#endif

/* Bound on layer 1 only: on layer 0 nothing changes. */
ZTEST(node_inputs, test_unassigned_on_this_layer)
{
	BIND({0, 1, B_A, B_B}, {1, 1, B_A, B_B});
	check_unassigned(WHEEL_GOLDEN);
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	begin();
	put_keymap();
	put_scroll_settings();
	put_encoders((const struct enc[]){{0, 1, B_A, B_B}}, 1);
	zassert_equal(push(), REMAPPR_CTRL_OK);
	check_unassigned(WHEEL_SETTINGS_GOLDEN);
#endif
}

/* ---- an encoder the config binds ----------------------------------------------- */

ZTEST(node_inputs, test_binding_replaces_the_wheel)
{
	BIND({0, ANY, B_A, B_B});
	turn(wheel, 1);
	turn(wheel, -2);
	wait();
	EXPECT("0 k 04\n0 k\n0 k 05\n0 k\n0 k 05\n0 k\n");

	/* The other encoder is still free. */
	mark();
	turn(hwheel, 2);
	wait();
	EXPECT(MOUSE ? "0 m 0 0 0 0 2\n" : "");

	BIND({1, ANY, B_A, B_B});
	turn(hwheel, 1);
	turn(wheel, 1);
	wait();
	EXPECT(MOUSE ? "0 k 04\n0 k\n0 m 0 0 0 1 0\n" : "0 k 04\n0 k\n");
}

/* An entry owns its encoder on its layer: a direction it leaves empty does
 * nothing. &pass is that direction's native control. */
ZTEST(node_inputs, test_one_direction_bound)
{
	BIND({0, ANY, B_A, NONE}, {1, ANY, B_PASS, B_B});
	turn(wheel, 1);
	turn(wheel, -3);
	wait();
	EXPECT("0 k 04\n0 k\n");
	mark();
	turn(hwheel, 2);
	turn(hwheel, -1);
	wait();
	EXPECT(MOUSE ? "0 m 0 0 0 0 2\n0 k 05\n0 k\n" : "0 k 05\n0 k\n");
}

ZTEST(node_inputs, test_layer_key_in_the_same_burst)
{
	BIND({0, 1, B_A, B_B});
	turn(wheel, 1);
	button(BTN_LAYER1, true);
	turn(wheel, 1);
	turn(wheel, -1);
	button(BTN_LAYER1, false);
	turn(wheel, -2);
	wait();
	EXPECT(MOUSE ? "0 m 0 0 0 1 0\n0 k 04\n0 k\n0 k 05\n0 k\n0 m 0 0 0 -2 0\n"
		     : "0 k 04\n0 k\n0 k 05\n0 k\n");
}

/* A layer-tap held past its term is the layer by the time the wheel turns. */
ZTEST(node_inputs, test_held_layer_tap)
{
	BIND({0, 1, B_A, B_B});
	button(BTN_HOLD1, true);
	k_msleep(250);
	mark();
	turn(wheel, 1);
	wait();
	EXPECT("0 k 04\n0 k\n");
	button(BTN_HOLD1, false);
	wait();
}

/* Each detent asks for itself: the first one locks layer 1, where the encoder is
 * free, so the other two scroll. */
ZTEST(node_inputs, test_detents_of_one_event_follow_the_layer)
{
	BIND({0, 0, B_LOCK1, NONE});
	turn(wheel, 3);
	wait();
	EXPECT(MOUSE ? "0 m 0 0 0 2 0\n" : "");
	zassert_equal(node_engine_layer(), 1);
}

ZTEST(node_inputs, test_binding_among_motion_and_buttons)
{
	BIND({0, ANY, B_A, NONE});
	move(5, -3);
	turn(wheel, 1);
	button(BTN_NATIVE, true);
	turn(hwheel, -1);
	turn(wheel, 1);
	button(BTN_NATIVE, false);
	wait();
	EXPECT(MOUSE ? "0 m 0 5 -3 0 0\n0 k 04\n0 k\n0 m 1 0 0 0 0\n0 m 1 0 0 0 -1\n"
		       "0 k 04\n0 k\n0 m 0 0 0 0 0\n"
		     : "0 k 04\n0 k\n0 k 04\n0 k\n");
}

#if defined(CONFIG_REMAPPR_NODE_MOUSE)
/* A click is two reports, in the pass that turned the encoder and at any rate. */
ZTEST(node_inputs, test_click_reaches_the_host)
{
	BIND({0, ANY, B_CLICK, NONE});
	turn(wheel, 1);
	wait();
	EXPECT("0 m 8 0 0 0 0\n0 m 0 0 0 0 0\n");
	mark();
	turn(wheel, 2);
	wait();
	EXPECT("0 m 8 0 0 0 0\n0 m 0 0 0 0 0\n0 m 8 0 0 0 0\n0 m 0 0 0 0 0\n");

	set_rate(125);
	turn(hwheel, 1);
	turn(wheel, 1);
	wait();
	EXPECT("0 m 0 0 0 0 1\n0 m 8 0 0 0 0\n8 m 0 0 0 0 0\n");
}
#endif

/* A swap in the middle of a turn: before it the old binding, after it the new. */
ZTEST(node_inputs, test_config_swapped_while_turning)
{
	BIND({0, ANY, B_A, B_B});
	turn(wheel, 1);
	begin();
	put_keymap();
	put_encoders((const struct enc[]){{0, ANY, B_B, B_A}}, 1);
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
	turn(wheel, 1);
	wait();
	zassert_not_null(strstr(got, "0 k 04\n0 k\n"));
	zassert_not_null(strstr(got, " k 05\n"));

	/* To no keymap at all: the wheel again. */
	button(BTN_LAYER1, true);
	wait();
	begin();
	zassert_equal(push(), REMAPPR_CTRL_OK);
	turn(wheel, 1);
	wait();
	EXPECT(MOUSE ? "0 m 0 0 0 1 0\n" : "");
	button(BTN_LAYER1, false);
	wait();
}

ZTEST(node_inputs, test_binding_does_not_run_in_recovery)
{
	BIND({0, ANY, B_A, B_B});
	zassert_ok(remappr_safe_mode_force_recovery(remappr_safe_mode_retained_backend()));
	node_boot_for(GOOD_MS);
	zassert_true(node_recovery());
	mark();
	turn(wheel, 1);
	wait();
	EXPECT(MOUSE ? "0 m 0 0 0 1 0\n" : "");
}

ZTEST(node_inputs, test_full_queue)
{
	size_t taps = 0U;

	BIND({0, ANY, B_A, NONE});
	for (int i = 0; i < DEPTH + 4; i++) {
		turn(wheel, 1);
	}
	wait();
	for (const char *p = got; (p = strstr(p, " k 04\n")) != NULL; p++) {
		taps++;
	}
	zassert_equal(taps, DEPTH, "%zu taps", taps);
	zassert_ok(strcmp(&got[got_len - 4U], "0 k\n"), "nothing held");
	mark();
	turn(wheel, 1);
	wait();
	EXPECT("0 k 04\n0 k\n");
}

/* ---- sliders ------------------------------------------------------------------- */

static size_t count(const char *what)
{
	size_t n = 0U;

	for (const char *p = got; (p = strstr(p, what)) != NULL; p++) {
		n++;
	}
	return n;
}

/* Its devicetree function, with no keymap and with one that leaves it alone. */
ZTEST(node_inputs, test_unassigned_slider)
{
	slide(200);
	zassert_within(brightness(), 200, 1);
	begin();
	put_keymap();
	zassert_equal(push(), REMAPPR_CTRL_OK);
	slide(90);
	zassert_within(brightness(), 90, 1);
	EXPECT("");
}

ZTEST(node_inputs, test_slider_steps_and_level)
{
	begin();
	put_keymap();
	put_slider(0);
	zassert_equal(push(), REMAPPR_CTRL_OK);
	slide(77); /* three of ten steps */
	zassert_equal(count(" k 04\n"), 3);
	zassert_equal(count(" k\n"), 3, "each is a whole tap");
	mark();
	slide(51);
	zassert_equal(count(" k 05\n"), 1);
	zassert_equal(count(" k 04\n"), 0);

	mark();
	button(BTN_LAYER1, true);
	slide(255);
	zassert_within(brightness(), 100, 1);
	button(BTN_LAYER1, false);
	wait();
	zassert_equal(count(" k"), 0);
}

/* ---- what the node says it has ---------------------------------------------------- */

ZTEST(node_inputs, test_only_what_the_node_has_is_accepted)
{
	const struct enc extra[] = {{2, ANY, B_A, B_B}};

	begin();
	put_keymap();
	put_encoders(extra, ARRAY_SIZE(extra));
	zassert_not_equal(push(), REMAPPR_CTRL_OK);

	begin();
	put_keymap();
	put_slider(1);
	zassert_not_equal(push(), REMAPPR_CTRL_OK);

	begin(); /* a binding needs the keymap it runs through */
	put_encoders(stored, ARRAY_SIZE(stored));
	zassert_not_equal(push(), REMAPPR_CTRL_OK);
}

ZTEST(node_inputs, test_the_app_sees_them)
{
	const uint32_t want = REMAPPR_CAP_ENCODERS | REMAPPR_CAP_SLIDERS;
	const struct remappr_config_pools *p = node_engine_pools();

	zassert_equal(remappr_caps_runtime() & want, want);
	zassert_equal(p->encoders_cap, 2 * (CONFIG_REMAPPR_NODE_ENGINE_LAYERS + 1));
	zassert_equal(p->sliders_cap, CONFIG_REMAPPR_NODE_ENGINE_LAYERS + 1);
}

ZTEST_SUITE(node_inputs, NULL, first_boot, before, after, NULL);
ZTEST_SUITE(node_positions, NULL, NULL, NULL, NULL, NULL); /* ../node_traces/src/test_positions.c */
