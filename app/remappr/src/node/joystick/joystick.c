/*
 * Remappr Firmware — joystick_node: the node runtime's joystick function (input-layout
 * plan §4; src/node/main.c boots it and runs the loop). In a node that is a keyboard
 * too, the keyboard takes the buttons' edges, boots the node and owns its config, and
 * any key may be bound to a gamepad action (joystick_action()).
 *
 * Zephyr input events — gpio-keys buttons and analog-axis samples — feed the
 * joystick model (lib/joystick). A button runs its bound action
 * (TBL_ACTION_BINDING) or its default: a d-pad direction moves the hat, any
 * other button reports position + 1. An analog sample goes to the AXES part,
 * which reads it through the unit's noise filter and calibration and the
 * part's deadzones, curve and invert; the config says which report axis it
 * drives. A radial stick's two inputs are shaped together.
 * Whenever the queue drains, the 17-byte report goes out if it changed: over
 * USB, or with the host-link arbiter over the one active link — the coordinator
 * of its cluster, else USB, else the 2.4 GHz dongle (input-layout plan §7).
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

#include <remappr/boot.h>
#include <remappr/function.h>
#include <remappr/hid_gamepad.h>
#include <remappr/joystick.h>
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
#include <remappr/slider.h>
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter */
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
#include <remappr/cluster_coord.h>
#elif defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
#include <remappr/cluster_fwd.h> /* a cluster member: the coordinator's uplink */
#define MEMBER 1
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif

#include "joystick_app.h"
#include "node_action.h"
#include "node_bringup.h"
#include "node_counts.h"
#include "node_input.h"
#if defined(CONFIG_REMAPPR_RGB_LED)
#include "node_lighting.h"
#endif
#include "node_sinks.h"
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif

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

void node_input_axis(const struct device *dev, uint16_t code, int32_t v)
{
	const int input = remappr_axes_feed(dev, code, v);

	if (input >= 0) {
		axis_update((uint8_t)input);
	}
}

/* ---- buttons ---------------------------------------------------------------- */

void joystick_action(const struct remappr_output_descriptor *d)
{
	switch (d->kind) {
	case REMAPPR_ACT_GAMEPAD_BUTTON:
		remappr_joy_button(&st, d->u.gamepad.index, d->pressed);
		break;
	case REMAPPR_ACT_GAMEPAD_HAT:
		remappr_joy_hat_dir(&st, d->u.gamepad.index, d->pressed);
		break;
	case REMAPPR_ACT_GAMEPAD_AXIS:
		remappr_joy_axis_hold(&st, d->u.gamepad.index, d->u.gamepad.value, d->pressed);
		break;
	default:
		break;
	}
	dirty = true;
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* a keyboard runs the actions itself (kb_sinks.c) */
static bool route_gamepad(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	joystick_action(d);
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
	.services = NODE_ACTION_SERVICES,
	.verbs = NODE_SYSTEM_VERBS,
};

/* Where a resolved action goes, by kind. One left out has no route here yet
 * and is refused (node_action.h). */
static const node_route_fn routes[] = {
#if defined(NODE_ENGINE_HAS_CONSUMER)
	[REMAPPR_ACT_CONSUMER] = route_consumer,
#endif
	[REMAPPR_ACT_SYSTEM] = node_local_route,
	[REMAPPR_ACT_OUTPUT] = node_local_route,
	[REMAPPR_ACT_LIGHTING] = node_local_route,
	[REMAPPR_ACT_GAMEPAD_BUTTON] = route_gamepad,
	[REMAPPR_ACT_GAMEPAD_HAT] = route_gamepad,
	[REMAPPR_ACT_GAMEPAD_AXIS] = route_gamepad,
};

static bool emit(const struct remappr_action *a, uint16_t pos, bool pressed)
{
	return node_action_run(REMAPPR_PERSONALITY_JOYSTICK_NODE, &action_caps, routes,
			       ARRAY_SIZE(routes), a, pos, pressed);
}
#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

/* Button @p pos's native control: a d-pad direction moves the hat, any other
 * button reports position + 1. The joystick state counts holds, so a native
 * press and a direct or engine one on the same output merge. */
static void native_edge(uint16_t pos, bool pressed)
{
	const uint16_t button = pos - NODE_GAMEPAD_BASE;

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	if (pos < NODE_GAMEPAD_BASE || button >= JOYSTICK_KEY_COUNT) {
		return; /* a key, or the pointer's */
	}
#endif
	const struct remappr_action fallback =
		remappr_joy_default_action(button, joystick_dpad_dir(joystick_key_code(button)));

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	const struct remappr_action_caps caps = {.functions = REMAPPR_FN_GAMEPAD};
	struct remappr_output_descriptor d;

	if (remappr_action_resolve(REMAPPR_PERSONALITY_JOYSTICK_NODE, &caps, &fallback, pressed,
				   &d) == REMAPPR_ACTION_OK) {
		joystick_action(&d);
	}
#else
	(void)emit(&fallback, pos, pressed);
	dirty = true;
#endif
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* Run button @p pos's bound action. False when it has none, or one a joystick
 * cannot do. Whoever takes the edge, it may change the report. */
static bool bound_edge(uint16_t pos, bool pressed, uint32_t time_us)
{
	const struct remappr_action *bound = joystick_binding(pos);

	ARG_UNUSED(time_us);
	dirty = true;
	return bound != NULL && emit(bound, pos, pressed);
}

#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
/* An encoder does what the config binds, else nothing. */
static bool encoder_step(uint8_t index, int32_t dir)
{
	(void)node_engine_encoder(index, dir);
	dirty = true;
	return true;
}
#endif

#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
static enum remappr_slider_result slider_bind(const struct remappr_slider_move *mv,
					      struct remappr_slider_level *level)
{
#if defined(CONFIG_REMAPPR_NODE_ENGINE) && defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
	dirty = true;
	return node_engine_slider(mv, level);
#else
	ARG_UNUSED(mv);
	ARG_UNUSED(level);
	return REMAPPR_SLIDER_UNBOUND; /* its devicetree function only */
#endif
}
#endif
#elif defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
/* The keyboard has asked the keymap already: what is left is the pointer's. */
static bool encoder_unbound(uint8_t index, int32_t dir)
{
	ARG_UNUSED(index);
	ARG_UNUSED(dir);
	return false;
}
#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

/* ---- the report ------------------------------------------------------------- */

/* With the arbiter, the report rides the one active link (USB, else the
 * dongle); without it, USB only. Non-zero = not taken, try again. A cluster's
 * coordinator merges it with its members' and sends it itself. */
static int submit(const uint8_t *buf)
{
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
	remappr_coord_gamepad(buf);
	return 0;
#elif defined(CONFIG_REMAPPR_HOST_LINK)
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

#if defined(MEMBER)
	/* The coordinator came or went: what is held goes to the other host too. By
	 * state, not at NODE_UPLINK_SWITCHED: a media key may have switched it first. */
	static bool sent_up;

	if (remappr_cluster_uplink_active() != sent_up) {
		sent_up = !sent_up;
		memset(last_sent, 0xFF, sizeof(last_sent)); /* no report looks like this */
		dirty = true;
	}
#endif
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

/* ---- the loop's sleep --------------------------------------------------------- */

/* Not asleep: a report the host has not taken is still worth retrying. */
static bool awake(void)
{
#if defined(CONFIG_REMAPPR_POWER)
	return remappr_power_svc_level() < REMAPPR_POWER_SLEEP;
#else
	return true;
#endif
}

/* While something is pending (a report the host has not taken, while awake; a
 * calibration capture; the uplink to a coordinator), the next busy tick. Asleep with nothing captured it waits
 * for an event only. */
static uint32_t joystick_wait_us(uint32_t wait)
{
	bool busy = (dirty && awake()) || remappr_axes_calibrating();

#if defined(MEMBER)
	busy |= remappr_cluster_fwd_pending() || remappr_cluster_uplink_settling();
#endif
	return busy ? MIN(wait, CONFIG_REMAPPR_JOYSTICK_BUSY_TICK_MS * 1000U) : wait;
}

#if !defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#error "the joystick boots through remappr_boot_run() (CONFIG_REMAPPR_BOOT_SEQUENCE)"
#endif

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* ---- boot: remappr_boot_run() sequences these (ruling Q16) ---- */

static int boot_hal(void)
{
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	return node_boot_hal(&(const struct node_engine_desc){
		.positions = (uint16_t)JOYSTICK_KEY_COUNT,
		.native = native_edge,
	});
#else
	return node_boot_hal(NULL);
#endif
}

static int boot_pipelines(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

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

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
	/* A cluster member (§9.2): it joins its parent over the upstream port, and
	 * reports through it only while the coordinator has a gamepad. */
	node_links_start(remappr_node_bus_init);
#else
	node_links_start(NULL);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	static struct remappr_rgb colors[NODE_LIGHTING_LAYERS * JOYSTICK_POSITIONS_MAX];

	node_lighting_boot(colors, ARRAY_SIZE(colors));
#endif
	return 0;
}

static const struct remappr_boot_ops boot_ops = {
	.hal_init = boot_hal,
	.board_caps = node_boot_caps,
	.config_load = joystick_config_boot_load,
	.pipelines_start = boot_pipelines,
	.transports_start = boot_transports,
	.default_personality = REMAPPR_PERSONALITY_JOYSTICK_NODE,
};
#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

static void joystick_run(enum node_phase phase)
{
	switch (phase) {
	case NODE_CHANGED:
		dirty = true;
		break;
	case NODE_TICK:
		remappr_axes_tick();
		break;
	case NODE_FOLLOW:
		follow_settings();
		/* Once the queue is empty: one report for a whole burst. */
		if (k_msgq_num_used_get(&node_input_msgq) == 0U) {
			flush();
		}
		break;
	default:
		break;
	}
}

REMAPPR_NODE_FN_DEFINE(node_fn_3_gamepad,
	.name = "joystick_node",
	.position = joystick_key_position,
	.native = native_edge,
	.wait_us = joystick_wait_us,
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	/* The keyboard boots the node, takes every edge and polls the sliders. */
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	.encoder = encoder_unbound,
#endif
#else
	.boot = &boot_ops,
	.edge = bound_edge,
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	.encoder = encoder_step,
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	.slider = slider_bind,
#endif
#endif
	.run = joystick_run,
);

#else /* !CONFIG_REMAPPR_HID_GAMEPAD */

/* No HID path (native_sim): the node logs its boot only. */
REMAPPR_NODE_FN_DEFINE(node_fn_3_gamepad, .name = "joystick_node");

#endif /* CONFIG_REMAPPR_HID_GAMEPAD */
