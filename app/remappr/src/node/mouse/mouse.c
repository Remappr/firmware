/*
 * Remappr Firmware — mouse_node: the node runtime's pointer function
 * (src/node/main.c boots it and runs the loop). It is a mouse, or in a node that is
 * a keyboard too, that keyboard's trackball: the keyboard then takes the buttons'
 * edges, boots the node and owns its config, and its mouse keys and cluster members
 * go into the one pointer report here (mouse_pointer.h).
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

#include <zephyr/dt-bindings/input/input-event-codes.h>

#include <remappr/action.h>
#include <remappr/boot.h>
#include <remappr/function.h>
#include <remappr/hid_mouse.h>
#include <remappr/mouse.h>
#include <remappr/report_rate.h>
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
#include <remappr/slider.h>
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter (N7) */
#include <remappr/node_election.h> /* REMAPPR_XPORT_BLE, the BLE sink's priority */
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
#include <remappr/cluster_fwd.h> /* cluster member: the coordinator's uplink */
#endif

#include "mouse_config.h"
#include "mouse_pointer.h"
#include "node_action.h"
#include "node_bringup.h"
#include "node_counts.h"
#include "node_hold.h"
#include "node_input.h"
#if defined(CONFIG_REMAPPR_RGB_LED)
#include "node_lighting.h"
#endif
#include "node_sinks.h"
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

struct remappr_mouse_acc mouse_acc;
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

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
static uint8_t members; /* buttons the cluster's members hold */
#define MEMBERS members
#else
#define MEMBERS 0U
#endif

/* An encoder or slider step is a whole tap at once, so a &mouse button it presses
 * is up again before the loop would report it down. A keyboard's macro may be too. */
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD) ||                                                       \
	(defined(CONFIG_REMAPPR_NODE_ENGINE) &&                                                    \
	 (defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS) ||                                          \
	  defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)))
#define TAPS 1
static uint8_t sent_buttons; /* as the last report had them */
#endif

/* One owner's edge on reported button @p idx; the report follows the count. */
static void hold_button(uint8_t idx, bool pressed)
{
	if (idx < REMAPPR_MOUSE_BUTTONS && node_hold_edge(&held[idx], pressed)) {
		remappr_mouse_button(&mouse_acc, idx, pressed || (MEMBERS & BIT(idx)) != 0U);
	}
}

/* Every button of this node up and every owner forgotten (a new config). */
static void release_buttons(void)
{
	memset(held, 0, sizeof(held));
	remappr_mouse_set_buttons(&mouse_acc, MEMBERS);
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
static uint32_t clock_us(void)
{
	return k_ticks_to_us_floor32(k_uptime_ticks());
}

#if defined(CONFIG_REMAPPR_REPORT_RATE)
/* The rate reports go out at, Hz (0 = unpaced): the set one, and over BLE no
 * more than one per connection interval. The stack holds only a few reports and
 * then blocks this loop, so a faster sensor would overflow the event queue and
 * lose motion that the accumulator adds up instead. */
static uint16_t report_hz(void)
{
	const uint16_t hz = mouse_rate_hz();

#if defined(CONFIG_REMAPPR_BLE) && defined(CONFIG_REMAPPR_HOST_LINK)
	/* shortcut: the shortest interval the link asks for (1.25 ms units); read the
	 * live one from ble.c if a host that insists on a longer one loses motion. */
	const uint16_t ble_hz = 1000000U / (CONFIG_BT_PERIPHERAL_PREF_MIN_INT * 1250U);
	const struct remappr_hid_sink *link = remappr_host_link_active();

	if (link != NULL && link->priority == REMAPPR_XPORT_BLE && (hz == 0U || hz > ble_hz)) {
		return ble_hz;
	}
#endif
	return hz;
}
#endif

/* µs until the next report may go (0 = now). */
static uint32_t pace_wait_us(uint32_t now)
{
#if defined(CONFIG_REMAPPR_REPORT_RATE)
	return remappr_report_rate_wait_us(now, last_sent_us, report_hz());
#else
	ARG_UNUSED(now);
	return 0U;
#endif
}

static void send(uint32_t now)
{
	struct remappr_radio_mouse report;

	held_back = false;
	if (remappr_mouse_snapshot(&mouse_acc, &report)) {
		last_sent_us = now;
#if defined(TAPS)
		sent_buttons = report.buttons;
#endif
		submit_report(&report);
	}
}

void mouse_flush(void)
{
	uint32_t now = clock_us();

	if (pace_wait_us(now) != 0U) {
		held_back = true;
		return;
	}
	send(now);
}

/* One edge of a button a binding presses. */
void mouse_binding_button(uint8_t idx, bool pressed)
{
#if defined(TAPS)
	/* The button's last edge is still unreported: it goes first, at any
	 * report rate.
	 * shortcut: more clicks in one pass than the USB queue holds
	 * (REMAPPR_HID_REPORT_QUEUE_DEPTH) lose some, and the host-link pays an
	 * owed release with the next report; pace them if a bench shows it. */
	if (idx < REMAPPR_MOUSE_BUTTONS &&
	    ((mouse_acc.buttons ^ sent_buttons) & BIT(idx)) != 0U) {
		send(clock_us());
	}
#endif
	hold_button(idx, pressed);
}

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
void mouse_members_hold(uint8_t buttons)
{
	members = buttons;
	for (uint8_t i = 0U; i < REMAPPR_MOUSE_BUTTONS; i++) {
		if (held[i] != 0U) {
			buttons |= BIT(i);
		}
	}
	remappr_mouse_set_buttons(&mouse_acc, buttons);
}
#endif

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
static uint32_t mouse_wait_us(uint32_t wait)
{
	if (held_back) {
		wait = MIN(wait, pace_wait_us(clock_us()));
	}
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (remappr_cluster_fwd_pending() || remappr_cluster_uplink_settling()) {
		wait = MIN(wait, report_period_us());
	}
#endif
	return wait;
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* a keyboard runs them itself (kb_sinks.c) */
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
	.services = BIT(REMAPPR_ACT_DEVICE) | NODE_ACTION_SERVICES,
	.verbs = NODE_SYSTEM_VERBS,
};

/* Where a resolved action goes, by kind. One left out has no route here yet
 * and is refused (node_action.h). */
static const node_route_fn routes[] = {
#if defined(NODE_ENGINE_HAS_CONSUMER)
	[REMAPPR_ACT_CONSUMER] = route_consumer,
#endif
	[REMAPPR_ACT_POINTER] = route_pointer,
	[REMAPPR_ACT_SYSTEM] = node_local_route,
	[REMAPPR_ACT_OUTPUT] = node_local_route,
	[REMAPPR_ACT_LIGHTING] = node_local_route,
	[REMAPPR_ACT_DEVICE] = route_device,
};

/* Run @p physical's bound action. False when it has none, or one this mouse
 * cannot do. */
static bool bound_edge(uint16_t physical, bool pressed, uint32_t time_us)
{
	const struct remappr_action *a = mouse_config_binding((uint8_t)physical);

	ARG_UNUSED(time_us);
	return a != NULL &&
	       node_action_run(REMAPPR_PERSONALITY_MOUSE_NODE, &action_caps, routes,
			       ARRAY_SIZE(routes), a, physical, pressed);
}

#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

/* The button's native control: the button the config maps it to. */
static void native_edge(uint16_t pos, bool pressed)
{
	const uint16_t physical = pos - NODE_POINTER_BASE;

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	if (pos < NODE_POINTER_BASE || physical >= REMAPPR_MOUSE_BUTTONS) {
		return; /* a key: it has none */
	}
#endif
	int to = remappr_mouse_map_button(mouse_config_motion(), (uint8_t)physical);

	if (to >= 0) {
		hold_button((uint8_t)to, pressed);
	}
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
/* &mouse from the engine: a KEY presses one of this mouse's buttons. Motion
 * and scroll keys have no repeat driver on a mouse node yet. */
static void engine_mouse(void *user, enum remappr_mouse_op op, uint8_t code, bool pressed)
{
	ARG_UNUSED(user);
	if (op == REMAPPR_MOUSE_KEY) {
		mouse_binding_button(code, pressed);
	} else if (pressed) {
		LOG_WRN("Pointer op %d on a mouse button: not supported here", (int)op);
	}
}
#endif

#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
static enum remappr_slider_result slider_bind(const struct remappr_slider_move *mv,
					      struct remappr_slider_level *level)
{
#if defined(CONFIG_REMAPPR_NODE_ENGINE) && defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
	const enum remappr_slider_result r = node_engine_slider(mv, level);

	mouse_flush(); /* a step may have clicked */
	return r;
#else
	ARG_UNUSED(mv);
	ARG_UNUSED(level);
	return REMAPPR_SLIDER_UNBOUND; /* its devicetree function only */
#endif
}
#endif
#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

/* End of an input report: transform its deltas, accumulate, send. */
void node_input_sync(void)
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
		remappr_mouse_move(&mouse_acc, out[0], out[1]);
	}
	if (raw.wheel != 0 || raw.hwheel != 0) {
		remappr_mouse_xform_wheel(&xform, m, raw.wheel, raw.hwheel, out);
		remappr_mouse_wheel(&mouse_acc, out[0], out[1]);
	}
	raw = (struct raw_sample){0};
	mouse_flush();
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
	mouse_flush();
}

/* ---- the input router's side (node_input.h) ---- */

/* The position of a BTN_* code, or -1 if unhandled: the first is HID button 0
 * (left), then right, middle, back/forward/side/extra/task. */
static int button_position(uint16_t code)
{
	switch (code) {
	case INPUT_BTN_LEFT:    return NODE_POINTER_BASE + 0;
	case INPUT_BTN_RIGHT:   return NODE_POINTER_BASE + 1;
	case INPUT_BTN_MIDDLE:  return NODE_POINTER_BASE + 2;
	case INPUT_BTN_BACK:    return NODE_POINTER_BASE + 3;
	case INPUT_BTN_FORWARD: return NODE_POINTER_BASE + 4;
	case INPUT_BTN_SIDE:    return NODE_POINTER_BASE + 5;
	case INPUT_BTN_EXTRA:   return NODE_POINTER_BASE + 6;
	case INPUT_BTN_TASK:    return NODE_POINTER_BASE + 7;
	default:                return -1;
	}
}

void node_input_motion(uint16_t code, int32_t value)
{
	switch (code) {
	case INPUT_REL_X:      raw.dx += value; break;
	case INPUT_REL_Y:      raw.dy += value; break;
	case INPUT_REL_WHEEL:  raw.wheel += value; break;
	case INPUT_REL_HWHEEL:
	case INPUT_REL_MISC:   raw.hwheel += value; break;
	default: break;
	}
}

#if !defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#error "the mouse boots through remappr_boot_run() (CONFIG_REMAPPR_BOOT_SEQUENCE)"
#endif

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* ---- boot: remappr_boot_run() sequences these (ruling Q16) ---- */

static int boot_hal(void)
{
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	return node_boot_hal(&(const struct node_engine_desc){
		.positions = REMAPPR_MOUSE_BUTTONS,
		.native = native_edge,
		.mouse = engine_mouse,
	});
#else
	return node_boot_hal(NULL);
#endif
}

static int boot_pipelines(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

	/* Before the radio: the config's radio settings are kept until it starts. */
	int err = mouse_config_init();

	if (err) {
		LOG_WRN("Mouse config init (%d); running on defaults", err);
	}
	memcpy(seen_map, mouse_config_motion()->button_map, sizeof(seen_map));
	seen_generation = mouse_config_generation();
	seen_applied = mouse_config_applied();

	remappr_mouse_reset(&mouse_acc);
	remappr_mouse_xform_reset(&xform);
	return 0;
}

static int boot_transports(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* D5: a cluster member joins its parent over the upstream port, and types
	 * through it only while the parent advertises cap 13 (MOTION, D5 ruling 6).
	 * The bus's main (REMAPPR_NODE_BUS_MAIN) is the coordinator instead (§9.1). */
	node_links_start(remappr_node_bus_init);
#else
	node_links_start(NULL);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	static struct remappr_rgb colors[NODE_LIGHTING_LAYERS * REMAPPR_MOUSE_BUTTONS];

	node_lighting_boot(colors, ARRAY_SIZE(colors));
#endif
	return 0;
}

static const struct remappr_boot_ops boot_ops = {
	.hal_init = boot_hal,
	.board_caps = node_boot_caps,
	.config_load = mouse_config_boot_load,
	.pipelines_start = boot_pipelines,
	.transports_start = boot_transports,
	.default_personality = REMAPPR_PERSONALITY_MOUSE_NODE,
};
#elif defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
/* The keyboard has asked the keymap already: what is left scrolls. */
static bool encoder_unbound(uint8_t index, int32_t dir)
{
	ARG_UNUSED(index);
	ARG_UNUSED(dir);
	return false;
}
#endif

/* shortcut: a link switch (NODE_UPLINK_SWITCHED) takes effect on the next report,
 * not at once, so a button held across it is released on the old link only then;
 * re-drive the report here if HIL shows that matters. */
static void mouse_run(enum node_phase phase)
{
	if (phase == NODE_CHANGED || (phase == NODE_LINKS && held_back)) {
		mouse_flush();
	} else if (phase == NODE_FOLLOW) {
		follow_settings();
	}
}

REMAPPR_NODE_FN_DEFINE(node_fn_2_pointer,
	.name = "mouse_node",
	.position = button_position,
	.native = native_edge,
	.wait_us = mouse_wait_us,
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	/* The keyboard boots the node, takes every edge and polls the sliders. */
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	.encoder = encoder_unbound,
#endif
#else
	.boot = &boot_ops,
	.edge = bound_edge,
#if defined(CONFIG_REMAPPR_NODE_INPUT_ENCODER)
	/* What no binding takes scrolls (node_input_motion()). The end of the
	 * encoder's input report sends what either did. */
	.encoder = node_engine_encoder,
#endif
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	.slider = slider_bind,
#endif
#endif
	.run = mouse_run,
);

#else /* !CONFIG_REMAPPR_HID_MOUSE */

/* No HID path (native_sim): the node logs its boot only. */
REMAPPR_NODE_FN_DEFINE(node_fn_2_pointer, .name = "mouse_node");

#endif /* CONFIG_REMAPPR_HID_MOUSE */
