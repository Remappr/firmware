/*
 * Remappr node runtime: the one main() of every input device image (keyboard,
 * mouse, joystick; docs/plans/universal-device-model.md §3.1, ruling Q16). The
 * functions the image links (node.h) supply the boot steps and their part of each
 * loop pass.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/watchdog.h>

#include "node.h"
#include "node_safe_mode.h"
#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/device_runtime.h>
#if defined(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_FWD)
#include <remappr/cluster_fwd.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
#include <remappr/cluster_coord.h>
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif
#include "node_counts.h" /* what this node has */
#include "node_input.h"
#if defined(CONFIG_REMAPPR_RGB_LED)
#include "node_lighting.h"
#endif
#endif

LOG_MODULE_REGISTER(remappr_node_main, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
static void run(enum node_phase phase)
{
	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		fn->run(phase);
	}
}

/* One loop pass. The order is part of the node's behavior: what the inputs did is
 * sent before a control request may change the config under it, and what a
 * request changed is followed in the same pass. */
static void pass(void)
{
	uint32_t wait = node_mark_good_wait_us();

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	wait = node_engine_wait_us(wait); /* tap-hold, macro steps */
#endif
#if defined(CONFIG_REMAPPR_NODE_ENGINE) && defined(CONFIG_REMAPPR_HOST_LINK) &&                    \
	!defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* its idle poll finds a retry */
	wait = node_engine_retry_wait_us(wait);
#endif
	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		wait = fn->wait_us(wait);
	}
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
	wait = remappr_coord_gamepad_wait_us(wait);
#endif
	if (node_input_run(wait, NODE_INPUT_BATCH)) {
		run(NODE_CHANGED); /* a release the full queue could not take */
	}
#if defined(CONFIG_REMAPPR_NODE_INPUT_SLIDER)
	STRUCT_SECTION_FOREACH(remappr_node_fn, fn) {
		if (fn->slider != NULL) {
			remappr_slider_poll(fn->slider);
		}
	}
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_LATE_US)
	/* §5.10: hold combo / tap-hold decisions for a member's late edge, only
	 * while this coordinator has a member (an engine reload clears it). */
	remappr_engine_set_late_us(node_engine_get(), (remappr_node_bus_is_main() &&
						       remappr_cluster_member_count() != 0U)
							      ? CONFIG_REMAPPR_CLUSTER_LATE_US
							      : 0U);
#endif
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	if (node_engine_poll()) {
		run(NODE_CHANGED); /* a decision or macro step that fell due */
	}
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	/* §5.4: advance the uplink's hysteresis, also when nothing is typed. */
	if (remappr_cluster_uplink_poll()) {
		run(NODE_UPLINK_SWITCHED);
	}
#endif
#if defined(CONFIG_REMAPPR_NODE_ENGINE) && defined(CONFIG_REMAPPR_HOST_LINK)
	/* A report no host took (all links down or refusing): a dropped release
	 * cannot stay held on the host. */
	node_engine_report_retry();
#endif
	run(NODE_LINKS);
#if defined(CONFIG_REMAPPR_CLUSTER_FWD)
	/* A cluster member's edges the bus refused, and its leftover motion. */
	remappr_cluster_fwd_retry();
#endif
	run(NODE_TICK);
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
	/* On this thread, so a COMMIT can activate a keymap safely. A node with no
	 * config store has no control core to serve. */
	remappr_device_runtime_control_poll();
#endif
#if defined(CONFIG_REMAPPR_RGB_LED) && defined(CONFIG_REMAPPR_NODE_ENGINE)
	node_lighting_follow(node_engine_layer());
#endif
	run(NODE_FOLLOW);
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
	/* After this node's own gamepad: one report for both. */
	remappr_coord_gamepad_run();
#endif
}
#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE */

int main(void)
{
	const struct remappr_node_fn *fn;

	STRUCT_SECTION_GET(remappr_node_fn, 0, &fn);

	LOG_INF("Remappr %s boot", fn->name);
#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
	if (fn->boot == NULL) {
		return 0;
	}

	struct remappr_boot_ops ops = *fn->boot;

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Boot counts this attempt and resolves RECOVERY on a trip. */
	node_safe_mode_begin(&ops);
#endif
	int err = remappr_boot_run(&ops, fn->boot_state);

	if (err) {
		return err;
	}

	const int wdt = remappr_watchdog_add("node loop");

	while (true) {
		remappr_watchdog_feed(wdt);
		pass();
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		node_mark_good_poll();
#endif
	}
#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE: none without the HID path */
	return 0;
}
