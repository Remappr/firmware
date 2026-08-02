/*
 * Remappr keyboard_node — node-bus HID forwarding (P7 universal node).
 *
 * The universal firmware runs on every node; a node's role (a static M4 pin for
 * now — CONFIG_REMAPPR_NODE_BUS_MAIN) decides which half of this compiles:
 *
 *   follower: it has no local host, so its engine's settled keyboard report is
 *              forwarded UPSTREAM over the node bus as per-key input events (the
 *              resolved HID usage carried in input_id). The follower already
 *              resolved its own keymap, so the wire carries the finished HID —
 *              the master does NOT re-process it.
 *   master:    a follower's forwarded key arrives on the upstream input sink and
 *              is driven straight onto the shared USB keyboard report, merging
 *              with the master's own local matrix keys.
 *
 * Keyboard usages, modifiers (0xE0..0xE7), and consumer/media keys are forwarded
 * today; mouse/pointer and encoder kinds are the documented follow-ups.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_NODE_BUS) && defined(CONFIG_REMAPPR_HID) &&          \
	defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/hid.h>
#include <remappr/hid_report.h>

LOG_MODULE_REGISTER(kb_node_bus, LOG_LEVEL_INF);

/* Both role halves compile in every node-bus build; the active role is chosen at
 * runtime (remappr_node_bus_is_main) in engine_report(). This node registers the
 * coordinator RX sink unconditionally (kb_node_bus_start).
 *
 * Coordinator: a follower's resolved key arrives as an input event carrying the
 * HID usage in input_id. Hand it to the merge (kb_sinks.c) — NOT straight to USB —
 * so it joins this node's local report in the union that drives whichever host
 * link is active (USB, else 2.4 GHz dongle, else BLE). No re-processing through
 * this node's keymap: the follower already resolved it. */
static void kb_on_remote_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);

	switch (ev->kind) {
	case REMAPPR_INPUT_KEY:
		kb_coordinator_apply_remote((uint8_t)ev->input_id, ev->pressed);
		LOG_INF("remote HID usage 0x%02x %s (node %u)",
			(uint8_t)ev->input_id, ev->pressed ? "down" : "up",
			ev->src);
		break;
	case REMAPPR_INPUT_CONSUMER:
		/* Full-state Consumer usage: input_id carries it, 0 on release. */
		kb_coordinator_apply_remote_consumer(ev->input_id);
		LOG_INF("remote consumer usage 0x%04x %s (node %u)", ev->input_id,
			ev->pressed ? "down" : "up", ev->src);
		break;
	default:
		return; /* encoder/pointer kinds -> mouse/joystick follow-up */
	}
}

/* Follower forward path. Last report forwarded upstream, so only changed keys
 * (edges) go on the wire. */
static struct remappr_kbd_state kb_fwd_last;
static uint8_t kb_fwd_seq;
/* §N5a: a role change (degrade/rejoin, fired on the node_bus thread) requests a
 * cache re-sync; it is consumed here on the engine thread — the sole writer of
 * kb_fwd_last — so the reset never races a live forward. */
static atomic_t kb_fwd_reset;

void kb_node_bus_reset_forward(void)
{
	atomic_set(&kb_fwd_reset, 1);
}

void kb_node_bus_forward(const struct remappr_kbd_state *state)
{
	if (atomic_cas(&kb_fwd_reset, 1, 0)) {
		/* Drop the stale edge-cache so every currently-held key re-emits as a
		 * fresh press upstream after a rejoin (no key silently stuck "already
		 * forwarded" against the old coordinator). */
		kb_fwd_last = (struct remappr_kbd_state){0};
		kb_fwd_seq = 0;
	}

	for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
		bool now = (state->bitmap[usage >> 3] &
			    (1U << (usage & 0x7))) != 0;
		bool was = (kb_fwd_last.bitmap[usage >> 3] &
			    (1U << (usage & 0x7))) != 0;

		if (now == was) {
			continue;
		}

		struct remappr_input_event ev = {
			.kind = REMAPPR_INPUT_KEY,
			.pressed = now,
			.seq = kb_fwd_seq++ & 0x7,
			.input_id = usage,
		};

		(void)remappr_node_bus_submit_input(&ev);
		LOG_INF("forward HID usage 0x%02x %s upstream", usage,
			now ? "down" : "up");
	}

	/* Modifiers (0xE0..0xE7) live in a separate byte, above the bitmap range,
	 * so the key loop above never sees them. Diff the modifier byte bit-for-bit
	 * and forward each changed bit as an ordinary INPUT_KEY usage (0xE0+bit);
	 * the master folds it back onto its modifier byte with
	 * remappr_kbd_set_modifier_key. Same wire kind, same edge-diff discipline as
	 * the key bitmap — an old master simply drops these usages (as today). */
	uint8_t mod_changed = state->modifiers ^ kb_fwd_last.modifiers;

	for (uint8_t bit = 0U; bit < 8U; bit++) {
		if ((mod_changed & (1U << bit)) == 0U) {
			continue;
		}

		bool now = (state->modifiers & (1U << bit)) != 0U;
		uint8_t usage = (uint8_t)(REMAPPR_KBD_MODIFIER_USAGE_MIN + bit);
		struct remappr_input_event ev = {
			.kind = REMAPPR_INPUT_KEY,
			.pressed = now,
			.seq = kb_fwd_seq++ & 0x7,
			.input_id = usage,
		};

		(void)remappr_node_bus_submit_input(&ev);
		LOG_INF("forward modifier usage 0x%02x %s upstream", usage,
			now ? "down" : "up");
	}

	kb_fwd_last = *state;
}

/* The follower's engine resolved a Consumer-page media key (e.g. Volume-Up).
 * It has no local host, so forward the full-state usage upstream as an
 * INPUT_CONSUMER event; the master routes it out the active host link. The
 * consumer callback already fires once per edge (usage on press, 0 on release),
 * so no diffing is needed — unlike the keyboard bitmap. */
void kb_node_bus_forward_consumer(uint16_t usage)
{
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_CONSUMER,
		.pressed = (usage != 0U),
		.seq = kb_fwd_seq++ & 0x7,
		.input_id = usage,
	};

	(void)remappr_node_bus_submit_input(&ev);
	LOG_INF("forward consumer usage 0x%04x %s upstream", usage,
		usage ? "down" : "up");
}

int kb_node_bus_start(void)
{
	int err = remappr_node_bus_init();

	if (err) {
		LOG_ERR("node_bus init failed (%d)", err);
		return err;
	}

	/* Register the coordinator RX sink unconditionally: whether a forwarded key
	 * is merged onto the active host link (coordinator) or this node forwards its
	 * own settled report upstream (follower) is decided per-report at runtime in
	 * engine_report(). A leaf follower simply never receives remote input. */
	remappr_node_bus_set_input_sink(kb_on_remote_input, NULL);
	LOG_INF("node_bus: runtime-role HID glue armed (role=%s)",
		remappr_node_bus_is_main() ? "coordinator" : "follower");
	return 0;
}

#endif /* CONFIG_REMAPPR_NODE_BUS && CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
