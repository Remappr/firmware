// pattern-check: skip — one remappr_hid_sink instance (the arbiter's Strategy) over the kb_node_bus forwarders.
/*
 * The cluster uplink (docs/universal-device-model.md §5.4): on a follower in
 * coordinated mode, the host-link arbiter's highest sink. Its reports go to the
 * coordinator over the node bus (kb_node_bus_forward*); while the uplink is not
 * ready (no parent, or cluster_mode ALONE) the arbiter falls through to this
 * node's own USB / radio / BLE and the node types alone.
 *
 * ready() is the hysteresis output: the uplink counts as up only once the link
 * has held for CONFIG_REMAPPR_CLUSTER_FALLBACK_MS, and as down likewise. The
 * sink is isolated, so a key held across a switch is released on the link it
 * leaves and kept off the new one until it is pressed again (ruling
 * 2026-11-19). A coordinator never uses it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/cluster.h>
#include <remappr/cluster_id.h>
#include <remappr/config_blob.h>
#include <remappr/hid_sink.h>
#include <remappr/host_link.h>
#include <remappr/node_bus.h>

#include "kb_internal.h"

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

static struct remappr_kbd_state up_state;
static struct remappr_cluster_hyst hyst;
static uint8_t mode = REMAPPR_CLUSTER_MODE_AUTO;
static atomic_t active;

#if defined(CONFIG_REMAPPR_CLUSTER_POWER)
static uint8_t power = REMAPPR_CLUSTER_POWER_AUTO;

/* §5.8: while coordinated, a FOLLOW (or AUTO: every link is wired) node takes
 * the coordinator's power level; alone it runs its own clock. */
static void power_follow_update(void)
{
	const bool follow = kb_uplink_active() && power != REMAPPR_CLUSTER_POWER_OWN;

	(void)remappr_node_bus_set_power_follow(follow);
}

void kb_uplink_set_power(uint8_t cluster_power)
{
	power = cluster_power;
	power_follow_update();
}

void kb_uplink_apply_power(const uint8_t *buf, size_t len)
{
	uint8_t cp = REMAPPR_CLUSTER_POWER_AUTO;

	if (remappr_config_decode_cluster_power(buf, len, &cp) != REMAPPR_CONFIG_OK ||
	    cp > REMAPPR_CLUSTER_POWER_OWN) {
		cp = REMAPPR_CLUSTER_POWER_AUTO; /* malformed or unknown: the default */
	}
	kb_uplink_set_power(cp);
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
	kb_node_bus_reset_forward();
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
			remappr_cluster_coordinator_major_ok();
	const bool out = remappr_cluster_hyst_step(&hyst, in, k_uptime_get(),
						   CONFIG_REMAPPR_CLUSTER_FALLBACK_MS);

	set_active(out);
	return out;
}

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
	kb_node_bus_forward(&up_state);
	return 0;
}

static int uplink_consumer(uint16_t usage)
{
	kb_node_bus_forward_consumer(usage);
	return 0;
}

static int uplink_sysctrl(uint16_t usage)
{
	kb_node_bus_forward_sysctrl(usage);
	return 0;
}

static const struct remappr_hid_sink uplink_sink = {
	.name = "cluster uplink",
	.priority = REMAPPR_HID_SINK_PRIO_CLUSTER_UPLINK,
	.ready = uplink_ready,
	.set_key = uplink_set_key,
	.set_modifiers = uplink_set_modifiers,
	.set_state = uplink_set_state,
	.submit = uplink_submit,
	.consumer = uplink_consumer,
	.sysctrl = uplink_sysctrl,
	.isolated = true,
};

void kb_uplink_register(void)
{
	if (remappr_host_link_register(&uplink_sink) != 0) {
		LOG_ERR("cluster uplink: no host-link slot");
	}
}

bool kb_uplink_active(void)
{
	return atomic_get(&active) != 0;
}

/* Run loop, every pass: advance the hysteresis even when nothing is typed,
 * and on a change re-drive the report so the arbiter switches now, releasing
 * what the link it leaves still holds. */
void kb_uplink_poll(void)
{
	const bool was = kb_uplink_active();

	if (uplink_ready() != was) {
		kb_report_redrive();
	}
}

void kb_uplink_set_mode(uint8_t cluster_mode)
{
	mode = cluster_mode;
}

void kb_uplink_apply_config(const uint8_t *buf, size_t len)
{
	uint8_t cm = REMAPPR_CLUSTER_MODE_AUTO;

	if (remappr_config_decode_cluster_mode(buf, len, &cm) != REMAPPR_CONFIG_OK ||
	    cm > REMAPPR_CLUSTER_MODE_ALONE) {
		cm = REMAPPR_CLUSTER_MODE_AUTO; /* malformed or unknown: the default */
	}
	kb_uplink_set_mode(cm);
	if (cm == REMAPPR_CLUSTER_MODE_ALONE) {
		LOG_INF("Config selects cluster mode alone");
	}
}
