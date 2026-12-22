/*
 * Remappr Firmware — joystick_node: the node runtime's joystick function (input-layout plan §4; src/node/main.c boots it and runs its step).
 *
 * Zephyr input events — gpio-keys buttons and analog-axis samples — feed the
 * joystick model (lib/joystick). A button runs its bound action
 * (TBL_ACTION_BINDING) or its default: a d-pad direction moves the hat, any
 * other button reports position + 1. An analog sample goes to the AXES part,
 * which reads it through the unit's noise filter and calibration and the
 * part's deadzones, curve and invert; the config says which report axis it
 * drives. A radial stick's two inputs are shaped together.
 * Whenever the queue drains, the 17-byte report goes out if it changed: over
 * USB, or with the host-link arbiter over the one active link — USB, else the
 * 2.4 GHz dongle (input-layout plan §7).
 *
 * Between events the loop serves the control plane (the device runtime: USB
 * control interface, and frames the dongle relays), so a COMMIT, a live JOYSTICK verb or a
 * calibration step changes the settings on this same thread.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB
 * controller), this compiles down to the boot log only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — resolved gamepad action kinds index a const route table (button, hat, axis hold), as app/mouse does

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "node.h"

LOG_MODULE_REGISTER(remappr_joystick, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID_GAMEPAD)

#include <string.h>

#include <zephyr/input/input.h>

#include <remappr/watchdog.h>
#include <remappr/app_loop.h>
#include <remappr/board_caps.h>
#include <remappr/boot.h>
#include <remappr/device_runtime.h>
#include <remappr/function.h>
#include <remappr/hid_gamepad.h>
#if defined(CONFIG_REMAPPR_HID)
#include <remappr/hid.h> /* keyboard interface beside the gamepad */
#endif
#include <remappr/joystick.h>
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter */
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif

#include "joystick_app.h"
#include "node_action.h"
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif

/* One input event handed from the input callback to the report loop. */
struct joy_evt {
	const struct device *dev;
	int32_t value;
	uint16_t code;
	uint8_t type;
};

K_MSGQ_DEFINE(joy_msgq, sizeof(struct joy_evt), CONFIG_REMAPPR_JOYSTICK_EVENT_QUEUE_DEPTH, 4);

/* Buttons (by binding position) whose release found the queue full: the loop
 * releases them once it has drained what was queued before. A later press
 * that queues clears the debt. */
static ATOMIC_DEFINE(joy_lost_release, MAX(JOYSTICK_KEY_COUNT, 1));

static struct remappr_device_runtime_input joy_input = {
	.msgq = &joy_msgq,
	.lost = joy_lost_release,
};

static struct remappr_joy_state st;
static int16_t value[REMAPPR_JOY_INPUTS_MAX];
static uint8_t last_sent[REMAPPR_JOY_REPORT_LEN];
static bool dirty = true; /* the first report goes out once the host is ready */
static uint32_t seen_generation;
static uint32_t seen_applied;

void joystick_state(struct remappr_control_joy_state *out)
{
	struct remappr_joy_report r;

	remappr_joy_snapshot(&st, &r);
	out->count = joystick_input_count();
	for (uint8_t i = 0; i < out->count; i++) {
		out->axis[i].raw = remappr_axes_raw(i);
		out->axis[i].value = value[i];
	}
	out->buttons = r.buttons;
	out->hat = r.hat;
}

/* ---- analog inputs ---------------------------------------------------------- */

static void axis_put(uint8_t input, int16_t v)
{
	const uint8_t out = joystick_out_axis(input);

	value[input] = v;
	if (out != REMAPPR_JOY_AXIS_OFF) {
		remappr_joy_set_axis(&st, out, v);
	}
	dirty = true;
}

/* Input @p input onto its report axis; a radial stick's partner moves too,
 * both from one shaping pass. */
static void axis_update(uint8_t input)
{
	int16_t v[2];
	uint8_t first;
	const uint8_t n = remappr_axes_values(input, v, &first);

	for (uint8_t k = 0; k < n; k++) {
		axis_put(first + k, v[k]);
	}
}

/* Every input again: a mapping may have moved, so the axes start centred. */
static void axes_rebuild(void)
{
	for (uint8_t a = 0; a < REMAPPR_GAMEPAD_AXES; a++) {
		remappr_joy_set_axis(&st, a, 0);
	}
	for (uint8_t i = 0; i < joystick_input_count(); i++) {
		axis_update(i);
	}
}

static void abs_edge(const struct device *dev, uint16_t code, int32_t v)
{
	const int input = remappr_axes_feed(dev, code, v);

	if (input >= 0) {
		axis_update((uint8_t)input);
	}
}

/* ---- buttons ---------------------------------------------------------------- */

static bool route_button(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	remappr_joy_button(&st, d->u.gamepad.index, d->pressed);
	return true;
}

static bool route_hat(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	remappr_joy_hat_dir(&st, d->u.gamepad.index, d->pressed);
	return true;
}

static bool route_axis(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	remappr_joy_axis_hold(&st, d->u.gamepad.index, d->u.gamepad.value, d->pressed);
	return true;
}

/* The system verbs a joystick does (action_caps), on press: show the charge on
 * its LEDs / display (no battery service = nothing shown), and forget its
 * dongle to pair afresh. */
static bool route_system(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	if (d->pressed) {
		(void)remappr_device_runtime_system_action((uint8_t)d->u.system.action);
	}
	return true;
}

#if defined(NODE_ENGINE_HAS_CONSUMER)
static bool route_consumer(uint16_t pos, const struct remappr_output_descriptor *d)
{
	node_engine_consumer(pos, d->pressed ? d->u.consumer.usage : 0U);
	return true;
}
#endif

/* What this image can carry out. */
static const struct remappr_action_caps action_caps = {
	.functions = REMAPPR_FUNCTION_BITS,
	.verbs = REMAPPR_DEVICE_RUNTIME_VERBS,
};

/* Where a resolved action goes, by kind. One left out has no route here yet
 * and is refused (node_action.h). */
static const node_route_fn routes[] = {
#if defined(NODE_ENGINE_HAS_CONSUMER)
	[REMAPPR_ACT_CONSUMER] = route_consumer,
#endif
	[REMAPPR_ACT_SYSTEM] = route_system,
	[REMAPPR_ACT_GAMEPAD_BUTTON] = route_button,
	[REMAPPR_ACT_GAMEPAD_HAT] = route_hat,
	[REMAPPR_ACT_GAMEPAD_AXIS] = route_axis,
};

static bool emit(const struct remappr_action *a, uint16_t pos, bool pressed)
{
	return node_action_run(REMAPPR_PERSONALITY_JOYSTICK_NODE, &action_caps, routes,
			       ARRAY_SIZE(routes), a, pos, pressed);
}

/* Button @p pos's native control: a d-pad direction moves the hat, any other
 * button reports position + 1. The joystick state counts holds, so a native
 * press and a direct or engine one on the same output merge. */
static void native_edge(uint16_t pos, bool pressed)
{
	const struct remappr_action fallback =
		remappr_joy_default_action(pos, joystick_dpad_dir(joystick_key_code(pos)));

	(void)emit(&fallback, pos, pressed);
	dirty = true;
}

/* A button edge (behavior-editing plan §1 button contract): its direct action,
 * else (none, or one a joystick cannot do) the engine when the keymap binds
 * the button, else its native control. */
static void key_edge(uint16_t code, bool pressed)
{
	int pos = joystick_key_position(code);

	if (pos < 0) {
		return;
	}

	const struct remappr_action *bound = joystick_binding((uint16_t)pos);

	if (bound != NULL && emit(bound, (uint16_t)pos, pressed)) {
		dirty = true;
		return;
	}
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (node_engine_owns((uint16_t)pos)) {
		node_engine_edge((uint16_t)pos, pressed);
		dirty = true;
		return;
	}
#endif
	native_edge((uint16_t)pos, pressed);
}

/* ---- the report ------------------------------------------------------------- */

/* With the arbiter, the report rides the one active link (USB, else the
 * dongle); without it, USB only. Non-zero = not taken, try again. */
static int submit(const uint8_t *buf)
{
#if defined(CONFIG_REMAPPR_HOST_LINK)
	return remappr_host_link_gamepad(buf);
#else
	return remappr_hid_gamepad_submit(buf);
#endif
}

/* Send the report if it changed; a busy or absent host keeps it pending. */
static void flush(void)
{
	struct remappr_joy_report r;
	uint8_t buf[REMAPPR_JOY_REPORT_LEN];

	if (!dirty) {
		return;
	}
	remappr_joy_snapshot(&st, &r);
	remappr_joy_report_encode(&r, buf);
	if (memcmp(buf, last_sent, sizeof(buf)) == 0) {
		dirty = false;
		return;
	}

	int err = submit(buf);

	if (err == 0) {
		memcpy(last_sent, buf, sizeof(buf));
		dirty = false;
	} else if (err != -EAGAIN) {
		LOG_WRN("Gamepad submit failed (%d)", err);
	}
}

/* The settings changed. A new config may rebind the buttons, so every hold is
 * released (a button held under the old binding would never see its release);
 * any change re-reads every axis. */
static void follow_settings(void)
{
	uint32_t gen = joystick_config_generation();

	if (joystick_config_applied() != seen_applied) {
		seen_applied = joystick_config_applied();
		seen_generation = gen;
		remappr_joy_reset(&st, joystick_hat_ways());
		axes_rebuild();
		return;
	}
	if (gen != seen_generation) {
		seen_generation = gen;
		axes_rebuild();
	}
}

/* ---- input ingress ---------------------------------------------------------- */

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_ABS && evt->type != INPUT_EV_KEY) {
		return;
	}

	struct joy_evt je = {
		.dev = evt->dev,
		.value = evt->value,
		.code = evt->code,
		.type = evt->type,
	};
	/* Never blocks the reporting driver (audit 2026-11 #10). A dropped axis
	 * sample is replaced by the next one; a button release that finds the
	 * queue full is owed instead, and paid by the loop after it drains. */
	const int pos = (evt->type == INPUT_EV_KEY) ? joystick_key_position(evt->code) : -1;

	(void)remappr_device_runtime_input_put(&joy_input, &je, pos, evt->value != 0);
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

static void apply_event(const struct joy_evt *je)
{
	if (je->type == INPUT_EV_ABS) {
		abs_edge(je->dev, je->code, je->value);
		return;
	}
	key_edge(je->code, je->value != 0);
}

/* Release the buttons whose release the full queue could not take. */
static void release_lost(void)
{
	int pos;

	while ((pos = remappr_device_runtime_input_take_lost(&joy_input, JOYSTICK_KEY_COUNT)) >=
	       0) {
		LOG_WRN("Button %d: release recovered from a full queue", pos);
		key_edge(joystick_key_code((uint16_t)pos), false);
	}
}

/* Not asleep: a report the host has not taken is still worth retrying. */
static bool awake(void)
{
#if defined(CONFIG_REMAPPR_POWER)
	return remappr_power_svc_level() < REMAPPR_POWER_SLEEP;
#else
	return true;
#endif
}

/* Sleep until an event, a wake (control request) or, while something is
 * pending (a report the host has not taken, while awake; a calibration
 * capture), the next busy tick; then apply everything queued (bounded) and any
 * owed release. Asleep with nothing captured it waits for an event only. */
static void wait_events(void)
{
	const bool busy = (dirty && awake()) || remappr_axes_calibrating();
	uint32_t wait_us = busy ? CONFIG_REMAPPR_JOYSTICK_BUSY_TICK_MS * 1000U
				: REMAPPR_APP_LOOP_FOREVER_US;
	struct joy_evt je;

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	wait_us = node_engine_wait_us(wait_us); /* tap-hold, macro steps */
#endif
	remappr_app_loop_wait(&joy_msgq, wait_us);
	for (uint32_t i = 0; i < CONFIG_REMAPPR_JOYSTICK_EVENT_QUEUE_DEPTH &&
			     k_msgq_get(&joy_msgq, &je, K_NO_WAIT) == 0; i++) {
		apply_event(&je);
	}
	release_lost();
}

#if !defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#error "the joystick boots through remappr_boot_run() (CONFIG_REMAPPR_BOOT_SEQUENCE)"
#endif

/* ---- boot: remappr_boot_run() sequences these (ruling Q16) ---- */

static int boot_hal(void)
{
	int err;

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Registered before the gamepad starts the shared USB device, so the
	 * control interface enumerates alongside it. */
	err = remappr_control_usb_init();
	if (err) {
		LOG_ERR("USB control init failed (%d)", err);
	}
#endif

#if defined(CONFIG_REMAPPR_HID)
	/* The board also declares the keyboard interface (keys, media keys and
	 * system control from the engine): the gamepad registers first, then
	 * the keyboard init enables the device once. */
	err = remappr_hid_gamepad_register();
	err = (err != 0) ? err : remappr_hid_init();
#else
	err = remappr_hid_gamepad_init();
#endif
	if (err) {
		LOG_ERR("HID gamepad init failed (%d)", err);
	}
	return err;
}

static const struct remappr_capabilities *boot_caps(void)
{
	static struct remappr_capabilities caps;

	caps.bits = remappr_caps_runtime();
	return &caps;
}

static int boot_pipelines(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* Before the config: applying it loads the keymap. */
	node_engine_init(&(const struct node_engine_desc){
		.positions = (uint16_t)JOYSTICK_KEY_COUNT,
		.native = native_edge,
	});
#endif
	int err = joystick_config_init();

	if (err) {
		LOG_WRN("Joystick config init (%d); running on defaults", err);
	}
	seen_applied = joystick_config_applied();
	seen_generation = joystick_config_generation();
	remappr_joy_reset(&st, joystick_hat_ways());
	axes_rebuild();
	return 0;
}

static int boot_transports(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	int err = remappr_radio_init();

	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still reports. */
	}
#endif
#if defined(CONFIG_REMAPPR_POWER)
	/* Idle clock: inputs keep it awake; after the timeouts the parts and the
	 * radio sleep (never on external power). */
	(void)remappr_power_svc_start();
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
	/* The USB (+ 2.4 GHz) gamepad sinks, now that their transports are up. */
	remappr_host_link_register_builtins();
#endif
	return 0;
}

static const struct remappr_boot_ops boot_ops = {
	.hal_init = boot_hal,
	.board_caps = boot_caps,
	.config_load = joystick_config_boot_load,
	.pipelines_start = boot_pipelines,
	.transports_start = boot_transports,
	.default_personality = REMAPPR_PERSONALITY_JOYSTICK_NODE,
};

/* One loop pass (the node runtime feeds the watchdog around it). */
static void step(void)
{
	wait_events();
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (node_engine_poll()) {
		dirty = true; /* a decision or macro step that fell due */
	}
#endif
	remappr_axes_tick();
	remappr_device_runtime_control_poll();
	follow_settings();
	if (k_msgq_num_used_get(&joy_msgq) == 0U) {
		flush();
	}
}

const struct node_function node_function = {
	.name = "joystick_node",
	.loop_name = "joystick loop",
	.boot = &boot_ops,
	.step = step,
};

#else /* !CONFIG_REMAPPR_HID_GAMEPAD */

/* No HID path (native_sim): the node logs its boot only. */
const struct node_function node_function = {
	.name = "joystick_node",
};

#endif /* CONFIG_REMAPPR_HID_GAMEPAD */
