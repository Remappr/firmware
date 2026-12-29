// pattern-check: skip — one remappr_hid_sink instance (the arbiter's Strategy) over the cluster forwarder.
/*
 * The cluster uplink (docs/plans/universal-device-model.md §5.4): on a follower in
 * coordinated mode, the host-link arbiter's highest sink. Its reports go to the
 * coordinator over the node bus (remappr_cluster_fwd_*); while the uplink is not
 * ready (no parent, or cluster_mode ALONE) the arbiter falls through to this
 * node's own USB / radio / BLE and the node types alone.
 *
 * ready() is the hysteresis output: the uplink counts as up only once the link
 * has held for CONFIG_REMAPPR_CLUSTER_FALLBACK_MS, and as down likewise. The
 * sink is isolated, so a key held across a switch is released on the link it
 * leaves and kept off the new one until it is pressed again (ruling
 * 2026-11-19). A coordinator never uses it.
 *
 * A keyboard's uplink takes the keyboard, consumer and system-control reports
 * (CONFIG_REMAPPR_CLUSTER_FWD_KBD); a mouse member's takes the pointer report
 * (CONFIG_REMAPPR_CLUSTER_FWD_MOUSE, D5) and is ready only under a parent that
 * advertises cap 13 (MOTION), so under any other the mouse types alone. A joystick's
 * takes the gamepad report (CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD, §9.2), likewise only
 * under a coordinator that has a gamepad. A keyboard with a pointer or a gamepad
 * (CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE) types through any parent; the forwarder holds
 * back what that one does not take.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/cluster.h>
#include <remappr/cluster_fwd.h>
#include <remappr/cluster_id.h>
#include <remappr/config_blob.h>
#include <remappr/hid_sink.h>
#include <remappr/host_link.h>
#include <remappr/hid_report.h>
#include <remappr/node_bus.h>
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE) || defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
#include <remappr/node_proto.h> /* REMAPPR_NODE_CAP_MOTION, REMAPPR_FN_REPORT_GAMEPAD */
#endif

LOG_MODULE_DECLARE(remappr_cluster, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_KBD) && !defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
static struct remappr_kbd_state up_state;
#endif
static struct remappr_cluster_hyst hyst;
static uint8_t mode = REMAPPR_CLUSTER_MODE_AUTO;
static atomic_t active;

#if defined(CONFIG_REMAPPR_CLUSTER_POWER)
static uint8_t power = REMAPPR_CLUSTER_POWER_AUTO;

/* §5.8: while coordinated, a FOLLOW (or AUTO: every link is wired) node takes
 * the coordinator's power level; alone it runs its own clock. */
static void power_follow_update(void)
{
	const bool follow = remappr_cluster_uplink_active() && power != REMAPPR_CLUSTER_POWER_OWN;

	(void)remappr_node_bus_set_power_follow(follow);
}

void remappr_cluster_uplink_set_power(uint8_t cluster_power)
{
	power = cluster_power;
	power_follow_update();
}

void remappr_cluster_uplink_apply_power(const uint8_t *buf, size_t len)
{
	uint8_t cp = REMAPPR_CLUSTER_POWER_AUTO;

	if (remappr_config_decode_cluster_power(buf, len, &cp) != REMAPPR_CONFIG_OK ||
	    cp > REMAPPR_CLUSTER_POWER_OWN) {
		cp = REMAPPR_CLUSTER_POWER_AUTO; /* malformed or unknown: the default */
	}
	remappr_cluster_uplink_set_power(cp);
}
#else
static inline void power_follow_update(void)
{
}
#endif

/* Follow the debounced uplink state; on each change drop the forward caches,
 * so nothing queued before the switch goes out after it. */
static void set_active(bool on)
{
	if ((atomic_set(&active, on ? 1 : 0) != 0) == on) {
		return;
	}
	remappr_cluster_fwd_reset();
	power_follow_update();
	LOG_INF("cluster uplink: %s", on ? "coordinated" : "alone");
}

static bool uplink_ready(void)
{
	if (remappr_node_bus_is_main()) {
		hyst = (struct remappr_cluster_hyst){0}; /* a coordinator types itself */
		set_active(false);
		return false;
	}
	/* §5.9: a coordinator of another firmware major is not typed through. */
	const bool in = mode != REMAPPR_CLUSTER_MODE_ALONE &&
			remappr_node_bus_my_short_id() != 0U &&
			remappr_cluster_coordinator_major_ok()
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE) && !defined(CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE)
			/* D5 ruling 6: motion goes only to a parent that takes it;
			 * otherwise a mouse runs alone on its own host link. */
			&& (remappr_node_bus_upstream_caps() & REMAPPR_NODE_CAP_MOTION) != 0U
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD) && !defined(CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE)
			/* A joystick likewise: a coordinator with a gamepad, or alone. */
			&& remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD)
#endif
			;
	const bool out = remappr_cluster_hyst_step(&hyst, in, k_uptime_get(),
						   CONFIG_REMAPPR_CLUSTER_FALLBACK_MS);

	set_active(out);
	return out;
}

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_KBD) && !defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
static void uplink_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&up_state, usage, pressed);
}

static void uplink_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&up_state, modifiers);
}

static void uplink_set_state(const struct remappr_kbd_state *state)
{
	up_state = *state;
}

/* The forwarder retries a refused edge itself, so the arbiter never sees a
 * refusal: one would count as a stall and fall through to this node's own host
 * without the hysteresis. */
static int uplink_submit(void)
{
	remappr_cluster_fwd_kbd(&up_state);
	return 0;
}

static int uplink_consumer(uint16_t usage)
{
	remappr_cluster_fwd_consumer(usage);
	return 0;
}

static int uplink_sysctrl(uint16_t usage)
{
	remappr_cluster_fwd_sysctrl(usage);
	return 0;
}
#endif /* CONFIG_REMAPPR_CLUSTER_FWD_KBD */

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE) && !defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
static int uplink_mouse(const struct remappr_radio_mouse *report)
{
	remappr_cluster_fwd_mouse(report);
	return 0;
}
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
/* Taken also while the coordinator has no gamepad: refused, it would be asked for
 * again and again. The forwarder keeps it for when that changes. */
static int uplink_gamepad(const uint8_t *report)
{
	remappr_cluster_fwd_gamepad(report);
	return 0;
}
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER) && defined(CONFIG_REMAPPR_CLUSTER_FWD_KBD)
/* §8.4: on an ESB peer the reports go up the device link as native radio input,
 * full state with a capture age, not as node-bus edges; the coordinator diffs
 * them into its merge. The radio only says -EAGAIN while it is not linked,
 * which the uplink's readiness already covers (it needs the join over it). */
static int peer_submit(void)
{
	const int err = remappr_radio_submit();

	return (err == -EAGAIN) ? 0 : err;
}

/* The wire's system usage is a u8 (see host_link_sinks.c radio_sysctrl). */
static int peer_sysctrl(uint16_t usage)
{
	if (usage > 0xFFU) {
		return -ENOTSUP;
	}
	return remappr_radio_input_system((uint8_t)usage);
}
#endif

static const struct remappr_hid_sink uplink_sink = {
	.name = "cluster uplink",
	.priority = REMAPPR_HID_SINK_PRIO_CLUSTER_UPLINK,
	.ready = uplink_ready,
#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_KBD)
	.set_key = remappr_radio_set_key,
	.set_modifiers = remappr_radio_set_modifiers,
	.submit = peer_submit,
	.consumer = remappr_radio_input_consumer,
	.sysctrl = peer_sysctrl,
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
	.mouse = remappr_radio_input_mouse,
#endif
#else /* the node bus over a wire: edges through the forwarder */
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_KBD)
	.set_key = uplink_set_key,
	.set_modifiers = uplink_set_modifiers,
	.set_state = uplink_set_state,
	.submit = uplink_submit,
	.consumer = uplink_consumer,
	.sysctrl = uplink_sysctrl,
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
	.mouse = uplink_mouse,
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
	.gamepad = uplink_gamepad,
#endif
#endif /* CONFIG_REMAPPR_CLUSTER_ESB_PEER */
	.isolated = true,
};

void remappr_cluster_uplink_register(void)
{
	if (remappr_host_link_register(&uplink_sink) != 0) {
		LOG_ERR("cluster uplink: no host-link slot");
	}
}

bool remappr_cluster_uplink_active(void)
{
	return atomic_get(&active) != 0;
}

bool remappr_cluster_uplink_settling(void)
{
	return hyst.want != hyst.out;
}

/* Run loop, every pass: advance the hysteresis even when nothing is typed;
 * on a change the caller re-drives its report so the arbiter switches now,
 * releasing what the link it leaves still holds. */
bool remappr_cluster_uplink_poll(void)
{
	/* Not the state just before: a media key asks ready() too, and first. */
	static bool told;
	const bool was = told;

	told = uplink_ready();
	return told != was;
}

void remappr_cluster_uplink_set_mode(uint8_t cluster_mode)
{
	mode = cluster_mode;
}

void remappr_cluster_uplink_apply_config(const uint8_t *buf, size_t len)
{
	uint8_t cm = REMAPPR_CLUSTER_MODE_AUTO;

	if (remappr_config_decode_cluster_mode(buf, len, &cm) != REMAPPR_CONFIG_OK ||
	    cm > REMAPPR_CLUSTER_MODE_ALONE) {
		cm = REMAPPR_CLUSTER_MODE_AUTO; /* malformed or unknown: the default */
	}
	remappr_cluster_uplink_set_mode(cm);
	if (cm == REMAPPR_CLUSTER_MODE_ALONE) {
		LOG_INF("Config selects cluster mode alone");
	}
}
