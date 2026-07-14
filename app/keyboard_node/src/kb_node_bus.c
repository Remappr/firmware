/*
 * Remappr keyboard_node — node-bus HID forwarding (P7 universal node).
 *
 * The universal firmware runs on every node; a node's role (a static M4 pin for
 * now — CONFIG_REMAPPR_NODE_BUS_MAIN) decides which half of this compiles:
 *
 *   satellite: it has no local host, so its engine's settled keyboard report is
 *              forwarded UPSTREAM over the node bus as per-key input events (the
 *              resolved HID usage carried in input_id). The satellite already
 *              resolved its own keymap, so the wire carries the finished HID —
 *              the master does NOT re-process it.
 *   master:    a satellite's forwarded key arrives on the upstream input sink and
 *              is driven straight onto the shared USB keyboard report, merging
 *              with the master's own local matrix keys.
 *
 * Only the keyboard report is forwarded today; consumer/mouse/joystick kinds and
 * modifier usages (0xE0..0xE7) are the documented follow-ups.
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

#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)

/* Master: a satellite's resolved key arrives as an input event carrying the HID
 * usage in input_id. Drive it straight onto the shared keyboard report — no
 * re-processing through this node's keymap (the satellite already resolved it).
 * It shares the HID bitmap with the local matrix keys, so the two merge; a
 * cross-submit union for simultaneous local+remote holds is a follow-up. */
static void kb_on_remote_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);

	if (ev->kind != REMAPPR_INPUT_KEY) {
		return; /* encoder/pointer kinds -> mouse/joystick follow-up */
	}

	remappr_hid_set_key((uint8_t)ev->input_id, ev->pressed);
	(void)remappr_hid_submit();
	LOG_INF("remote HID usage 0x%02x %s (node %u)", (uint8_t)ev->input_id,
		ev->pressed ? "down" : "up", ev->src);
}

#else /* satellite */

/* Last report forwarded upstream, so only changed keys (edges) go on the wire. */
static struct remappr_kbd_state kb_fwd_last;
static uint8_t kb_fwd_seq;

void kb_node_bus_forward(const struct remappr_kbd_state *state)
{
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

	kb_fwd_last = *state;
	/* Modifier usages (0xE0..0xE7) are a follow-up — the bench key is Space. */
}

#endif /* CONFIG_REMAPPR_NODE_BUS_MAIN */

int kb_node_bus_start(void)
{
	int err = remappr_node_bus_init();

	if (err) {
		LOG_ERR("node_bus init failed (%d)", err);
		return err;
	}

#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
	remappr_node_bus_set_input_sink(kb_on_remote_input, NULL);
	LOG_INF("node_bus master: satellite HID -> host merge armed");
#else
	LOG_INF("node_bus satellite: local HID -> upstream forward armed");
#endif
	return 0;
}

#endif /* CONFIG_REMAPPR_NODE_BUS && CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
