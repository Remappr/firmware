/*
 * Remappr Firmware — mouse_node: the node runtime's mouse function (src/node/main.c boots it and runs its step).
 *
 * Zephyr input events (relative motion, wheel, buttons) are gathered per input
 * report (the sync flag marks its end), passed through the motion transform the
 * config sets (lib/mouse: DPI scaling, acceleration curve, axis swap/inverts,
 * scroll divisor, button remap; app src/mouse_config.c), coalesced by the
 * accumulator into one report and sent over the host link (USB first, then the
 * 2.4 GHz dongle).
 *
 * Between events the loop serves the control plane (the device runtime: USB
 * control interface and the dongle relay), so a COMMIT or a live MOUSE verb
 * changes the settings on this same thread.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB
 * controller), this compiles down to the boot log only — keeping the CI smoke
 * build/run green.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "node.h"

LOG_MODULE_REGISTER(remappr_mouse, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID_MOUSE)

#include <string.h>

#include <remappr/watchdog.h>
#include <remappr/action.h>
#include <remappr/app_loop.h>
#include <remappr/board_caps.h>
#include <remappr/boot.h>
#include <remappr/device_runtime.h>
#include <remappr/function.h>
#include <remappr/hid_mouse.h>
#if defined(CONFIG_REMAPPR_HID)
#include <remappr/hid.h> /* keyboard interface beside the pointer */
#endif
#include <remappr/mouse.h>
#include <remappr/report_rate.h>
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter (N7) */
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
#include <remappr/cluster_fwd.h> /* cluster member: the coordinator's uplink */
#endif

#include "mouse_config.h"
#include "node_action.h"
#include "node_hold.h"
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif

/* Raw deltas of the current input report, transformed together at its sync so
 * the acceleration curve sees the sample's real speed. */
struct raw_sample {
	int32_t dx;
	int32_t dy;
	int32_t wheel;
	int32_t hwheel;
};

static struct remappr_mouse_acc acc;
static struct remappr_mouse_xform xform;
/* Report pacing (mouse_rate_hz(); input-layout plan §1): when the last report
 * went, and whether one is waiting for its slot while the accumulator keeps
 * coalescing. Unpaced (rate 0) nothing ever waits. */
static uint32_t last_sent_us;
static bool held_back;
static struct raw_sample raw;
static uint32_t seen_generation;
static uint32_t seen_applied;
static uint8_t seen_map[REMAPPR_MOUSE_BUTTONS];
/* Owners holding each reported button: a native press, a direct action, the
 * engine (behavior-editing plan §1 button contract 4). */
static uint8_t held[REMAPPR_MOUSE_BUTTONS];

/* One owner's edge on reported button @p idx; the report follows the count. */
static void hold_button(uint8_t idx, bool pressed)
{
	if (idx < REMAPPR_MOUSE_BUTTONS && node_hold_edge(&held[idx], pressed)) {
		remappr_mouse_button(&acc, idx, pressed);
	}
}

/* Every button up and every owner forgotten (a new config). */
static void release_buttons(void)
{
	memset(held, 0, sizeof(held));
	remappr_mouse_set_buttons(&acc, 0U);
}

/* Coalesced report sink. With the host-link arbiter compiled in, the report
 * rides the single highest-priority ready transport (USB -> 2.4 GHz -> BLE),
 * matching the keyboard node — no double-emit when a wired node is still paired
 * to a dongle. Without the arbiter it falls back to fanning to every compiled
 * transport directly (each submit no-ops with -EAGAIN when its host isn't ready). */
static void submit_report(const struct remappr_radio_mouse *m)
{
#if defined(CONFIG_REMAPPR_HOST_LINK)
	remappr_host_link_mouse(m);
#else
	int err = remappr_hid_mouse_submit(m);

	if (err && err != -EAGAIN) {
		LOG_WRN("HID mouse submit failed (%d)", err);
	}
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_input_mouse(m);
	if (err && err != -EAGAIN) {
		LOG_WRN("Radio mouse submit failed (%d)", err);
	}
#endif
#endif /* CONFIG_REMAPPR_HOST_LINK */
}

/* Free-running µs clock (wraps every ~71.6 min; the pacer takes modular
 * differences). Tick resolution, not the ms uptime: 1 kHz pacing needs it. */
static uint32_t now_us(void)
{
	return k_ticks_to_us_floor32(k_uptime_ticks());
}

/* µs until the next report may go at the set rate (0 = now). */
static uint32_t pace_wait_us(uint32_t now)
{
#if defined(CONFIG_REMAPPR_REPORT_RATE)
	return remappr_report_rate_wait_us(now, last_sent_us, mouse_rate_hz());
#else
	ARG_UNUSED(now);
	return 0U;
#endif
}

static void flush(void)
{
	struct remappr_radio_mouse report;
	uint32_t now = now_us();

	if (pace_wait_us(now) != 0U) {
		held_back = true;
		return;
	}
	held_back = false;
	if (remappr_mouse_snapshot(&acc, &report)) {
		last_sent_us = now;
		submit_report(&report);
	}
}

#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
/* One report period: the set rate, else the pointer interface's poll period
 * (its devicetree in-polling-period-us). A cluster member drains leftover
 * motion one MOTION / SCROLL record per period (D5 ruling 2). */
static uint32_t report_period_us(void)
{
	const uint16_t hz = mouse_rate_hz();

	return (hz != 0U) ? 1000000U / hz
			  : DT_PROP_OR(DT_NODELABEL(hid_mouse), in_polling_period_us, 1000);
}
#endif

/* How long the loop may sleep: until a held-back report's slot, else until an
 * input event or a control request wakes it (audit 2026-11 #1). A cluster
 * member with records still owed, or an uplink still settling after a join or
 * a loss, wakes one report period later. */
static uint32_t loop_wait_us(void)
{
	uint32_t wait = held_back ? pace_wait_us(now_us()) : REMAPPR_APP_LOOP_FOREVER_US;

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	wait = node_engine_wait_us(wait); /* tap-hold, macro steps */
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (remappr_cluster_fwd_pending() || remappr_cluster_uplink_settling()) {
		wait = MIN(wait, report_period_us());
	}
#endif
	return wait;
}

/* ---- button actions (TBL_ACTION_BINDING; input-layout plan §3) ---- */

/* A mouse button reported as a button (POINTER KEY). Other pointer ops (move,
 * scroll) are not a mouse button's to make yet. */
static bool route_pointer(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	if (d->u.pointer.op != REMAPPR_MOUSE_KEY) {
		return false;
	}
	hold_button(d->u.pointer.code, d->pressed);
	return true;
}

static bool route_device(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);
	mouse_config_device_action(d->u.device.action, d->u.device.value,
				   d->pressed);
	return true;
}

/* The system verbs a mouse does (action_caps), on press: show the charge on its
 * LEDs / display (no battery service = nothing shown), and forget its dongle to
 * pair afresh. */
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
	.services = BIT(REMAPPR_ACT_DEVICE),
	.verbs = REMAPPR_DEVICE_RUNTIME_VERBS,
};

/* Where a resolved action goes, by kind. One left out has no route here yet
 * and is refused (node_action.h). */
static const node_route_fn routes[] = {
#if defined(NODE_ENGINE_HAS_CONSUMER)
	[REMAPPR_ACT_CONSUMER] = route_consumer,
#endif
	[REMAPPR_ACT_POINTER] = route_pointer,
	[REMAPPR_ACT_SYSTEM] = route_system,
	[REMAPPR_ACT_DEVICE] = route_device,
};

/* Run @p physical's bound action. False when it has none, or one this mouse
 * cannot do: then the button map applies. */
static bool bound_edge(uint8_t physical, bool pressed)
{
	const struct remappr_action *a = mouse_config_binding(physical);

	return a != NULL &&
	       node_action_run(REMAPPR_PERSONALITY_MOUSE_NODE, &action_caps, routes,
			       ARRAY_SIZE(routes), a, physical, pressed);
}

/* The button's native control: the button the config maps it to. */
static void native_edge(uint16_t physical, bool pressed)
{
	int to = remappr_mouse_map_button(mouse_config_motion(), (uint8_t)physical);

	if (to >= 0) {
		hold_button((uint8_t)to, pressed);
	}
}

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
/* &mouse from the engine: a KEY presses one of this mouse's buttons. Motion
 * and scroll keys have no repeat driver on a mouse node yet. */
static void engine_mouse(void *user, enum remappr_mouse_op op, uint8_t code, bool pressed)
{
	ARG_UNUSED(user);
	if (op == REMAPPR_MOUSE_KEY) {
		hold_button(code, pressed);
	} else if (pressed) {
		LOG_WRN("Pointer op %d on a mouse button: not supported here", (int)op);
	}
}
#endif

/* A physical button edge (plan §1 button contract): its direct action, else
 * the engine when the keymap binds it, else its native control. */
static void button_edge(int physical, bool pressed)
{
	if (physical < 0 || bound_edge((uint8_t)physical, pressed)) {
		return;
	}
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (node_engine_owns((uint16_t)physical)) {
		node_engine_edge((uint16_t)physical, pressed);
		return;
	}
#endif
	native_edge((uint16_t)physical, pressed);
}

/* End of an input report: transform its deltas, accumulate, send. */
static void sample_done(void)
{
	const struct remappr_mouse_motion *m = mouse_config_motion();
	int32_t out[2];

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (raw.dx != 0 || raw.dy != 0 || raw.wheel != 0 || raw.hwheel != 0) {
		node_engine_pointer_active(mouse_config_auto_layer_ms());
	}
#endif
	if (raw.dx != 0 || raw.dy != 0) {
		remappr_mouse_xform_move(&xform, m, raw.dx, raw.dy, out);
		remappr_mouse_move(&acc, out[0], out[1]);
	}
	if (raw.wheel != 0 || raw.hwheel != 0) {
		remappr_mouse_xform_wheel(&xform, m, raw.wheel, raw.hwheel, out);
		remappr_mouse_wheel(&acc, out[0], out[1]);
	}
	raw = (struct raw_sample){0};
	flush();
}

/* The settings changed (a COMMIT, a live verb or a DPI button): drop the
 * carried remainders, and release every button if the map or the button
 * actions may have changed, since a button held under the old ones would never
 * see its release under the new ones. */
static void follow_settings(void)
{
	const struct remappr_mouse_motion *m = mouse_config_motion();

	if (mouse_config_generation() == seen_generation) {
		return;
	}
	seen_generation = mouse_config_generation();
	remappr_mouse_xform_reset(&xform);
	if (memcmp(seen_map, m->button_map, sizeof(seen_map)) == 0 &&
	    mouse_config_applied() == seen_applied) {
		return;
	}
	memcpy(seen_map, m->button_map, sizeof(seen_map));
	seen_applied = mouse_config_applied();
	release_buttons();
	flush();
}

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)

/* ---- Phase E: shared UI input service (opt-in) --------------------------
 *
 * The shared subsys/remappr/ui/input ingress owns the INPUT_CALLBACK + queue;
 * this loop drains a neutral remappr_ui_raw and routes it through the pure
 * lib/ui/input pointer normalizer. Enabled with CONFIG_REMAPPR_UI_INPUT_SVC=y;
 * the legacy hand-rolled path below is the default. */

#include <remappr/ui_input.h>
#include <remappr/ui_input_svc.h>

static void apply_event(const struct remappr_ui_raw *ev)
{
	if (ev->type == REMAPPR_UI_EV_REL) {
		switch (remappr_ui_pointer_axis(ev->code)) {
		case REMAPPR_UI_AXIS_DX:     raw.dx += ev->value; break;
		case REMAPPR_UI_AXIS_DY:     raw.dy += ev->value; break;
		case REMAPPR_UI_AXIS_WHEEL:  raw.wheel += ev->value; break;
		case REMAPPR_UI_AXIS_HWHEEL: raw.hwheel += ev->value; break;
		default: break;
		}
	} else if (ev->type == REMAPPR_UI_EV_KEY) {
		button_edge(remappr_ui_pointer_button_index(ev->code),
			    remappr_ui_value_pressed(ev->value));
	}
	if (ev->sync) {
		sample_done();
	}
}

/* Sleep until the shared ingress wakes the loop (it has no queue of ours to
 * wait on), then apply what it queued. */
static void wait_events(uint32_t wait_us)
{
	struct remappr_ui_raw ev;

	remappr_app_loop_wait(NULL, wait_us);
	for (uint32_t i = 0; i < CONFIG_REMAPPR_UI_INPUT_SVC_QUEUE_DEPTH &&
			     remappr_ui_input_get(&ev, K_NO_WAIT) == 0; i++) {
		apply_event(&ev);
	}
}

static void ingress_init(void)
{
	(void)remappr_ui_input_svc_init();
}

#else /* legacy hand-rolled ingress (default) */

#include <zephyr/input/input.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

/* Raw pointer event handed from the input callback to the report loop. The
 * sync flag marks an input report boundary — the cue to coalesce and submit. */
struct mouse_evt {
	int32_t  value; /* widest first: 8 bytes per queued sample, not 12 */
	uint16_t code;
	uint8_t  type;
	uint8_t  sync;
};

K_MSGQ_DEFINE(mouse_msgq, sizeof(struct mouse_evt), CONFIG_REMAPPR_MOUSE_EVENT_QUEUE_DEPTH, 4);

/* Buttons whose release found the queue full: the loop releases them once it
 * has drained what was queued before (a dropped release is a button stuck
 * down on the host). A later press that queues clears the debt. */
static ATOMIC_DEFINE(mouse_lost_release, REMAPPR_MOUSE_BUTTONS);

static struct remappr_device_runtime_input mouse_input = {
	.msgq = &mouse_msgq,
	.lost = mouse_lost_release,
};

static int button_index(uint16_t code);

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_REL && evt->type != INPUT_EV_KEY) {
		return;
	}

	struct mouse_evt me = {
		.type = evt->type,
		.code = evt->code,
		.value = evt->value,
		.sync = evt->sync,
	};
	/* Never blocks the reporting driver (audit 2026-11 #10). A dropped
	 * motion sample is merely lost; a button release that finds the queue
	 * full is owed instead, and paid by the loop after it drains. */
	const int b = (evt->type == INPUT_EV_KEY) ? button_index(evt->code) : -1;

	(void)remappr_device_runtime_input_put(&mouse_input, &me, b, evt->value != 0);
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

/* Map a BTN_* code to its 0-based HID mouse button index, or -1 if unhandled.
 * Bit 0 left, 1 right, 2 middle, then back/forward/side/extra/task. */
static int button_index(uint16_t code)
{
	switch (code) {
	case INPUT_BTN_LEFT:    return 0;
	case INPUT_BTN_RIGHT:   return 1;
	case INPUT_BTN_MIDDLE:  return 2;
	case INPUT_BTN_BACK:    return 3;
	case INPUT_BTN_FORWARD: return 4;
	case INPUT_BTN_SIDE:    return 5;
	case INPUT_BTN_EXTRA:   return 6;
	case INPUT_BTN_TASK:    return 7;
	default:                return -1;
	}
}

static void apply_event(const struct mouse_evt *me)
{
	if (me->type == INPUT_EV_REL) {
		switch (me->code) {
		case INPUT_REL_X:      raw.dx += me->value; break;
		case INPUT_REL_Y:      raw.dy += me->value; break;
		case INPUT_REL_WHEEL:  raw.wheel += me->value; break;
		case INPUT_REL_HWHEEL:
		case INPUT_REL_MISC:   raw.hwheel += me->value; break;
		default: break;
		}
	} else { /* INPUT_EV_KEY */
		button_edge(button_index(me->code), me->value != 0);
	}
	if (me->sync) {
		sample_done();
	}
}

/* Release the buttons whose release the full queue could not take. */
static void release_lost(void)
{
	bool any = false;
	int b;

	while ((b = remappr_device_runtime_input_take_lost(&mouse_input,
							   REMAPPR_MOUSE_BUTTONS)) >= 0) {
		LOG_WRN("Button %d: release recovered from a full queue", b);
		button_edge(b, false);
		any = true;
	}
	if (any) {
		flush();
	}
}

/* Sleep until an event, a wake or @p wait_us, then apply everything queued
 * (bounded, so control is served between bursts) and any owed release. */
static void wait_events(uint32_t wait_us)
{
	struct mouse_evt me;

	remappr_app_loop_wait(&mouse_msgq, wait_us);
	for (uint32_t i = 0; i < CONFIG_REMAPPR_MOUSE_EVENT_QUEUE_DEPTH &&
			     k_msgq_get(&mouse_msgq, &me, K_NO_WAIT) == 0; i++) {
		apply_event(&me);
	}
	release_lost();
}

static void ingress_init(void)
{
}

#endif /* CONFIG_REMAPPR_UI_INPUT_SVC */

#if !defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#error "the mouse boots through remappr_boot_run() (CONFIG_REMAPPR_BOOT_SEQUENCE)"
#endif

/* ---- boot: remappr_boot_run() sequences these (ruling Q16) ---- */

static int boot_hal(void)
{
	int err;

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Registered before the HID mouse starts the shared USB device, so the
	 * control interface enumerates alongside the pointer. */
	err = remappr_control_usb_init();
	if (err) {
		LOG_ERR("USB control init failed (%d)", err);
	}
#endif

#if defined(CONFIG_REMAPPR_HID)
	/* The board also declares the keyboard interface (keys, media keys and
	 * system control from the engine): it registers the pointer with its
	 * own and enables the device once. */
	err = remappr_hid_init();
#else
	err = remappr_hid_mouse_init();
#endif
	if (err) {
		LOG_ERR("HID mouse init failed (%d)", err);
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
		.positions = REMAPPR_MOUSE_BUTTONS,
		.native = native_edge,
		.mouse = engine_mouse,
	});
#endif
	/* Before the radio: the config's radio settings are kept until it starts. */
	int err = mouse_config_init();

	if (err) {
		LOG_WRN("Mouse config init (%d); running on defaults", err);
	}
	memcpy(seen_map, mouse_config_motion()->button_map, sizeof(seen_map));
	seen_generation = mouse_config_generation();
	seen_applied = mouse_config_applied();

	ingress_init();
	remappr_mouse_reset(&acc);
	remappr_mouse_xform_reset(&xform);
	return 0;
}

static int boot_transports(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	int err = remappr_radio_init();

	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still moves. */
	}
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* D5: a cluster member. It joins its parent over the upstream port; a
	 * failed bus is not fatal, the mouse types alone on its own links. */
	if (remappr_node_bus_init() != 0) {
		LOG_ERR("node_bus init failed; running alone");
	}
#endif
#if defined(CONFIG_REMAPPR_POWER)
	/* Idle clock: inputs keep it awake; after the timeouts the parts and the
	 * radio sleep (never on external power). */
	(void)remappr_power_svc_start();
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
	/* Register the USB (+ 2.4 GHz) pointer sinks now that their transports are
	 * up, so the report rides one arbitrated host link (N7). */
	remappr_host_link_register_builtins();
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	/* Above every local link while coordinated (§5.4): only under a parent
	 * that advertises cap 13 (MOTION, D5 ruling 6). */
	remappr_cluster_uplink_register();
#endif
	return 0;
}

static const struct remappr_boot_ops boot_ops = {
	.hal_init = boot_hal,
	.board_caps = boot_caps,
	.config_load = mouse_config_boot_load,
	.pipelines_start = boot_pipelines,
	.transports_start = boot_transports,
	.default_personality = REMAPPR_PERSONALITY_MOUSE_NODE,
};

/* One loop pass (the node runtime feeds the watchdog around it). */
static void step(void)
{
	wait_events(loop_wait_us());
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (node_engine_poll()) {
		flush(); /* a decision or macro step that fell due */
	}
#endif
	if (held_back) {
		flush();
	}
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	/* shortcut: a link switch takes effect on the next report, not at once, so a
	 * button held across it is released on the old link only then; re-drive the
	 * report here if HIL shows that matters. */
	(void)remappr_cluster_uplink_poll();
	remappr_cluster_fwd_retry(); /* leftover motion, refused edges */
#endif
	remappr_device_runtime_control_poll();
	follow_settings();
}

const struct node_function node_function = {
	.name = "mouse_node",
	.loop_name = "mouse loop",
	.boot = &boot_ops,
	.step = step,
};

#else /* !CONFIG_REMAPPR_HID_MOUSE */

/* No HID path (native_sim): the node logs its boot only. */
const struct node_function node_function = {
	.name = "mouse_node",
};

#endif /* CONFIG_REMAPPR_HID_MOUSE */
