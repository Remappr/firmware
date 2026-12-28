/*
 * The sinks every node shares (app/remappr/src/node/node_sinks.c,
 * node_lighting.c), on a mouse and on a joystick: the config's lights at boot, on
 * a push and never in recovery, and lighting, haptic, BLE host and system
 * bindings on the buttons. A build that has none of them refuses the binding.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/drivers/led_strip.h>
#include <zephyr/input/input.h>
#include <zephyr/ztest.h>

#include <remappr/action.h>
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/device_config.h>
#include <remappr/haptic.h>
#include <remappr/link_profile.h>
#include <remappr/safe_mode.h>
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h>
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif
#if defined(CONFIG_TEST_NODE_BLE)
#include <remappr/ble.h>
#endif

#include "node_run.h"
#include "node_safe_mode.h"

#define BUTTONS 8U

#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#define PERSONALITY REMAPPR_PERSONALITY_MOUSE_NODE
static const uint16_t codes[BUTTONS] = {
	INPUT_BTN_LEFT, INPUT_BTN_RIGHT, INPUT_BTN_MIDDLE, INPUT_BTN_BACK,
	INPUT_BTN_FORWARD, INPUT_BTN_SIDE, INPUT_BTN_EXTRA, INPUT_BTN_TASK,
};
#else
#define PERSONALITY REMAPPR_PERSONALITY_JOYSTICK_NODE
static const uint16_t codes[BUTTONS] = {
	INPUT_BTN_SOUTH, INPUT_BTN_EAST, INPUT_BTN_NORTH, INPUT_BTN_WEST,
	INPUT_BTN_TL, INPUT_BTN_TR, INPUT_BTN_SELECT, INPUT_BTN_START,
};
#endif

static void button(unsigned int pos, bool pressed)
{
	(void)input_report_key(NULL, codes[pos], pressed ? 1 : 0, true, K_FOREVER);
	k_msleep(20);
}

static void click(unsigned int pos)
{
	button(pos, true);
	button(pos, false);
}

/* ---- configs --------------------------------------------------------------- */

struct cell {
	uint8_t type;
	uint16_t tap;
	uint16_t hold;
};

static struct bb b;
static uint32_t version;

static void blob_begin(void)
{
	bb_init(&b);
	bb_personality(&b, PERSONALITY);
}

/* Button i runs keys[i] on layer 0; the rest, and layer 1, are native. */
static void put_keymap(const struct cell *keys, uint16_t n)
{
	uint16_t idx[2U * BUTTONS] = {0};

	bb_layer(&b, 2, BUTTONS, 200, 0);
	bb_behaviors_begin(&b, n + 1U);
	bb_behavior(&b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	for (uint16_t i = 0; i < n; i++) {
		bb_behavior(&b, keys[i].type, 0, 0, keys[i].tap, keys[i].hold, 0, 0, 0);
		idx[i] = i + 1U;
	}
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, ARRAY_SIZE(idx));
}

/* The COMMIT's answer to a config that binds button 0 to @p key. */
static uint8_t push_key(struct cell key)
{
	blob_begin();
	put_keymap(&key, 1);
	node_blob_end(&b, ++version);
	return node_push(&b);
}

static uint8_t push_action(struct remappr_action a)
{
	blob_begin();
	bb_actions_begin(&b, 1, BUTTONS);
	bb_action(&b, 6, a.kind, a.code, a.arg0, a.arg1);
	bb_actions_end(&b);
	node_blob_end(&b, ++version);
	return node_push(&b);
}

#define HUE_CONFIG 100U
#define HUE_OTHER  7U

static void put_lighting(uint8_t hue)
{
	bb_table_begin(&b, REMAPPR_TBL_LIGHTING, 1);
	bb_put8(&b, 1); /* one target */
	bb_put8(&b, REMAPPR_LIGHT_UNDERGLOW);
	bb_put8(&b, REMAPPR_RGB_SOLID);
	bb_put8(&b, hue);
	bb_put8(&b, 255);
	bb_put8(&b, 200);
	bb_put8(&b, 0);
	bb_table_end(&b);
}

/* Button 6 reports itself. */
static bool native6(void)
{
	button(6, true);

	const bool native = node_buttons == BIT(6);

	button(6, false);
	zassert_equal(node_buttons, 0U, "released");
	return native;
}

/* The first config, in flash before the first boot (node_store()). */
static void *store_lights(void)
{
	const struct cell key = {REMAPPR_BH_SYSTEM, REMAPPR_SYS_CLEAR_STORAGE};

	blob_begin();
	/* A keymap: the store gate needs the engine before the first boot opens it.
	 * Later boots here keep the engine's static state, so only this one shows it. */
	put_keymap(&key, 1);
	if (IS_ENABLED(CONFIG_REMAPPR_RGB_LED)) {
		put_lighting(HUE_CONFIG);
	}
	node_blob_end(&b, ++version);
	node_store(&b, PERSONALITY);
	node_boot_for(GOOD_MS);
	zassert_true(remappr_device_config_active(NULL), "the first boot keeps the config");
#if defined(CONFIG_REMAPPR_RGB_LED)
	struct remappr_rgb_sync s;

	zassert_true(remappr_rgb_led_current(&s) && s.hue == HUE_CONFIG, "the first boot");
#endif
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	node_power_lost();
	node_boot_for(GOOD_MS);
	zassert_false(node_recovery());
}

ZTEST(node_sinks, test_a_verb_nothing_does_is_refused)
{
	zassert_not_equal(push_key((struct cell){REMAPPR_BH_SYSTEM, REMAPPR_SYS_SWAP_KEYS}),
			  REMAPPR_CTRL_OK);
	zassert_not_equal(push_key((struct cell){REMAPPR_BH_OUTPUT, REMAPPR_OUT_USB,
						 REMAPPR_OUTPUT_NO_PROFILE}), REMAPPR_CTRL_OK);
	zassert_not_equal(push_key((struct cell){REMAPPR_BH_PERIPHERAL, REMAPPR_PERIPH_MIDI}),
			  REMAPPR_CTRL_OK);
}

/* A direct action on a button the node does not have. */
ZTEST(node_sinks, test_an_action_past_the_buttons_is_refused)
{
	blob_begin();
	bb_actions_begin(&b, 1, 255);
	bb_action(&b, 200, REMAPPR_ACT_CONSUMER, 0xE9, 0, 0);
	bb_actions_end(&b);
	node_blob_end(&b, ++version);
	zassert_not_equal(node_push(&b), REMAPPR_CTRL_OK);
}

/* A config labelled for a keyboard: the node takes one it can apply, runs it
 * after a restart too, and stays what it is (composable-node plan §3.6). */
ZTEST(node_sinks, test_a_config_with_a_keyboard_label)
{
	const struct cell key = {REMAPPR_BH_NONE};
	const struct {
		uint16_t table; /* one more, empty */
		bool taken;
	} cases[] = {
		{REMAPPR_TBL_CLUSTER, false},
		{REMAPPR_TBL_DONGLE, false},
		{REMAPPR_TBL_MOUSE, false}, /* a joystick's; malformed on a mouse */
		{REMAPPR_TBL_NAMES, true},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		bb_init(&b);
		bb_personality(&b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
		put_keymap(&key, 1);
		bb_table_begin(&b, cases[i].table, 1);
		bb_put16(&b, 0);
		bb_table_end(&b);
		node_blob_end(&b, ++version);
		zassert_equal(node_push(&b) == REMAPPR_CTRL_OK, cases[i].taken, "table %u",
			      cases[i].table);
	}
	for (int boot = 0; boot < 2; boot++) {
		button(0, true);
		zassert_equal(node_buttons, 0U, "blocked by the keymap");
		button(0, false);
		zassert_true(native6());
		node_power_lost();
		node_boot_for(GOOD_MS);
	}

	bb_init(&b);
	bb_personality(&b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	put_keymap(&key, 1);
	put_lighting(HUE_OTHER);
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b) == REMAPPR_CTRL_OK, IS_ENABLED(CONFIG_REMAPPR_RGB_LED));

	bb_init(&b);
	bb_personality(&b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	bb_layer(&b, 1, BUTTONS - 1U, 200, 0);
	bb_behaviors_begin(&b, 1);
	bb_behavior(&b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, (const uint16_t[BUTTONS]){0}, BUTTONS - 1U);
	node_blob_end(&b, ++version);
	zassert_not_equal(node_push(&b), REMAPPR_CTRL_OK, "another number of keys");
}

ZTEST(node_sinks, test_system_verb)
{
	zassert_equal(push_key((struct cell){REMAPPR_BH_SYSTEM, REMAPPR_SYS_CLEAR_STORAGE}),
		      REMAPPR_CTRL_OK);
	zassert_true(remappr_device_config_active(NULL));
	click(0);
	zassert_false(remappr_device_config_active(NULL), "wiped from the keymap");

	zassert_equal(push_action(remappr_action_system(REMAPPR_SYS_CLEAR_STORAGE)),
		      REMAPPR_CTRL_OK);
	click(6);
	zassert_false(remappr_device_config_active(NULL), "and from a direct action");

	/* One nothing does leaves the button native. */
	zassert_equal(push_action(remappr_action_system(REMAPPR_SYS_SWAP_KEYS)), REMAPPR_CTRL_OK);
	zassert_true(native6());
}

#if defined(CONFIG_REMAPPR_RGB_LED)

/* ---- the lights ------------------------------------------------------------- */

#define STRIP DT_NODELABEL(count_strip)

static struct led_rgb px[BUTTONS];

static int strip_update(const struct device *dev, struct led_rgb *p, size_t n)
{
	ARG_UNUSED(dev);
	memcpy(px, p, MIN(n, BUTTONS) * sizeof(px[0]));
	return 0;
}

static size_t strip_length(const struct device *dev)
{
	ARG_UNUSED(dev);
	return BUTTONS;
}

static DEVICE_API(led_strip, strip_api) = {
	.update_rgb = strip_update,
	.length = strip_length,
};

DEVICE_DT_DEFINE(STRIP, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
		 &strip_api);

/* Per-key colors: button 0 red on layer 0, green on layer 1. */
static void put_colors(void)
{
	uint8_t rgb[2U * BUTTONS * 3U] = {0};

	rgb[0] = 0xFF;
	rgb[BUTTONS * 3U + 1U] = 0xFF;
	bb_rgb(&b, 2, BUTTONS, true, rgb);
}

static struct remappr_rgb_sync lights(void)
{
	struct remappr_rgb_sync s = {0};

	zassert_true(remappr_rgb_led_current(&s));
	return s;
}

/* A reset loses what the LEDs showed; the static state here does not. */
static void lights_lost(void)
{
	const struct remappr_rgb_sync other = {
		.effect = REMAPPR_RGB_SOLID, .hue = HUE_OTHER, .sat = 255U, .val = 200U,
	};

	remappr_rgb_led_set_keymap(NULL);
	zassert_ok(remappr_rgb_led_set(&other));
}

ZTEST(node_sinks, test_stored_lights_run_at_boot_not_in_recovery)
{
	blob_begin();
	put_lighting(HUE_CONFIG);
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
	zassert_equal(lights().hue, HUE_CONFIG, "at once on a push");

	lights_lost();
	node_boot_for(GOOD_MS);
	zassert_equal(lights().hue, HUE_CONFIG, "at boot");

	lights_lost();
	zassert_ok(remappr_safe_mode_force_recovery(remappr_safe_mode_retained_backend()));
	node_boot_for(GOOD_MS);
	zassert_true(node_recovery());
	zassert_not_equal(lights().hue, HUE_CONFIG, "the stored config is the suspect");

	/* A push is the way out, and its lights run. */
	blob_begin();
	put_lighting(HUE_CONFIG + 1U);
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
	zassert_equal(lights().hue, HUE_CONFIG + 1U);
}

ZTEST(node_sinks, test_per_key_colors_follow_the_layer)
{
	const struct cell keys[] = {{REMAPPR_BH_MOMENTARY, 0, 1}};

	blob_begin();
	put_keymap(keys, ARRAY_SIZE(keys));
	put_colors();
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
	k_msleep(50);
	zassert_true(px[0].r == 0xFF && px[0].g == 0U, "layer 0");

	button(0, true);
	k_msleep(50);
	zassert_true(px[0].r == 0U && px[0].g == 0xFF, "layer 1");
	button(0, false);
	k_msleep(50);
	zassert_true(px[0].r == 0xFF && px[0].g == 0U, "back");

	lights_lost();
	k_msleep(50);
	zassert_true(px[1].r != 0U, "the effect, not the map");
	node_boot_for(GOOD_MS);
	zassert_true(px[0].r == 0xFF && px[1].r == 0U, "the stored map runs at boot");

	/* A config without colors takes them away. */
	zassert_equal(push_action(remappr_action_consumer(0xE9)), REMAPPR_CTRL_OK);
	k_msleep(50);
	zassert_true(px[1].r != 0U);
}

ZTEST(node_sinks, test_lighting_bindings)
{
	const struct remappr_lighting_event off = {.action = REMAPPR_LIGHT_OFF};

	zassert_equal(push_key((struct cell){REMAPPR_BH_LIGHTING, REMAPPR_LIGHT_TOGGLE,
					     REMAPPR_LIGHT_UNDERGLOW}), REMAPPR_CTRL_OK);
	lights_lost();
	click(0);
	zassert_equal(lights().effect, REMAPPR_RGB_OFF);
	click(0);
	zassert_equal(lights().effect, REMAPPR_RGB_SOLID);

	zassert_equal(push_action(remappr_action_lighting(&off)), REMAPPR_CTRL_OK);
	zassert_false(native6(), "the binding took it");
	zassert_equal(lights().effect, REMAPPR_RGB_OFF);
}

/* ---- haptics ---------------------------------------------------------------- */

ZTEST(node_sinks, test_haptic_binding)
{
	zassert_equal(push_key((struct cell){REMAPPR_BH_PERIPHERAL, REMAPPR_PERIPH_HAPTIC,
					     REMAPPR_HAPTIC_CLICK}), REMAPPR_CTRL_OK);
	zassert_equal(remappr_haptic_current_amplitude(), 0U);
	(void)input_report_key(NULL, codes[0], 1, true, K_FOREVER);
	k_msleep(4);
	zassert_true(remappr_haptic_current_amplitude() > 0U, "it plays");
	k_msleep(500);
	button(0, false);
	zassert_equal(remappr_haptic_current_amplitude(), 0U);
}

/* ---- the BLE host ----------------------------------------------------------- */

static int next_calls;
static int selected = -1;
static bool host_fast;

int remappr_ble_init(void)
{
	return 0;
}

struct remappr_profile_mgr *remappr_ble_profiles(void)
{
	return NULL;
}

void remappr_ble_apply_action(void *user, uint32_t action)
{
	ARG_UNUSED(user);
	ARG_UNUSED(action);
}

int remappr_ble_select_profile(uint8_t idx)
{
	selected = idx;
	return 0;
}

int remappr_ble_next_profile(void)
{
	next_calls++;
	return 0;
}

int remappr_ble_prev_profile(void)
{
	return 0;
}

int remappr_ble_clear_profile(uint8_t idx)
{
	ARG_UNUSED(idx);
	return 0;
}

void remappr_ble_set_host_fast(bool fast)
{
	host_fast = fast;
}

ZTEST(node_sinks, test_ble_host_bindings)
{
	next_calls = 0;
	zassert_equal(push_key((struct cell){REMAPPR_BH_OUTPUT, REMAPPR_OUT_BT_NEXT,
					     REMAPPR_OUTPUT_NO_PROFILE}), REMAPPR_CTRL_OK);
	click(0);
	zassert_equal(next_calls, 1);

	zassert_equal(push_action(remappr_action_output(REMAPPR_OUT_BLE, 2)), REMAPPR_CTRL_OK);
	zassert_false(native6());
	zassert_equal(selected, 2);

	/* There is no transport choice to make: the button stays native. */
	zassert_equal(push_action(remappr_action_output(REMAPPR_OUT_USB,
							REMAPPR_OUTPUT_NO_PROFILE)),
		      REMAPPR_CTRL_OK);
	zassert_true(native6());
}

ZTEST(node_sinks, test_link_profile_sets_the_ble_host_mode)
{
	const struct remappr_link_profile_override fast = {
		.knob = REMAPPR_LPK_BLE_HOST_MODE, .value = REMAPPR_BLE_HOST_MODE_FAST,
	};

	blob_begin();
	bb_link_profile(&b, REMAPPR_LINK_PROFILE_BALANCED, &fast, 1);
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
	zassert_true(host_fast);

	host_fast = false;
	node_boot_for(GOOD_MS);
	zassert_true(host_fast, "at boot");

	blob_begin();
	node_blob_end(&b, ++version);
	zassert_equal(node_push(&b), REMAPPR_CTRL_OK);
	zassert_false(host_fast, "battery without the table");
}

#else /* !CONFIG_REMAPPR_RGB_LED: none of the outputs */

ZTEST(node_sinks, test_bindings_with_no_output_are_refused)
{
	const struct remappr_lighting_event off = {.action = REMAPPR_LIGHT_OFF};

	zassert_not_equal(push_key((struct cell){REMAPPR_BH_LIGHTING, REMAPPR_LIGHT_TOGGLE}),
			  REMAPPR_CTRL_OK);
	zassert_not_equal(push_key((struct cell){REMAPPR_BH_PERIPHERAL, REMAPPR_PERIPH_HAPTIC,
						 REMAPPR_HAPTIC_CLICK}), REMAPPR_CTRL_OK);
	zassert_not_equal(push_key((struct cell){REMAPPR_BH_OUTPUT, REMAPPR_OUT_BT_NEXT,
						 REMAPPR_OUTPUT_NO_PROFILE}), REMAPPR_CTRL_OK);

	/* A direct action nothing carries out leaves the button native. */
	zassert_equal(push_action(remappr_action_lighting(&off)), REMAPPR_CTRL_OK);
	zassert_true(native6());
	zassert_equal(push_action(remappr_action_output(REMAPPR_OUT_BT_NEXT, 0)),
		      REMAPPR_CTRL_OK);
	zassert_true(native6());
}

#endif

ZTEST_SUITE(node_sinks, NULL, store_lights, before, NULL, NULL);
