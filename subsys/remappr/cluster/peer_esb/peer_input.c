// Pattern check: no GoF pattern (-) — rejected — one diff function plus the mini-hub callback that feeds it
/*
 * ESB peer: the member's native input into the coordinator's merge
 * (docs/plans/universal-device-model.md §8.4, D6 part 4).
 *
 * The member sends full-state input packets (keyboard, consumer, system, mouse)
 * with a capture age. Here each one is diffed against what was taken from it
 * before and the changes leave as the input events a member's node bus would
 * carry (mode B: resolved HID usages, D5 pointer records), stamped in cluster
 * time from the age. They go to the node-bus thread, which takes them in as if
 * read off the esb-peer port, so the merge, the held-key release on departure
 * and the latency histogram are the ones every member uses.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/behavior_table.h> /* REMAPPR_MOUSE_KEY */
#include <remappr/hid_report.h>
#include <remappr/mouse.h>          /* REMAPPR_MOUSE_BUTTON_MAX */
#include <remappr/node_bus.h>
#include <remappr/node_proto_msg.h>
#include <remappr/peer_esb.h>

LOG_MODULE_REGISTER(remappr_peer_input, LOG_LEVEL_INF);

static void emit_kbd(struct remappr_peer_input *st, const uint8_t *kbd,
		     remappr_peer_input_emit_cb emit, struct remappr_input_event *ev, void *user)
{
	const uint8_t mods = (uint8_t)(st->kbd[0] ^ kbd[0]);

	ev->kind = REMAPPR_INPUT_KEY;
	for (uint8_t bit = 0U; bit < 8U; bit++) {
		if ((mods & BIT(bit)) == 0U) {
			continue;
		}
		ev->input_id = (uint16_t)(REMAPPR_KBD_MODIFIER_USAGE_MIN + bit);
		ev->pressed = (kbd[0] & BIT(bit)) != 0U;
		emit(ev, user);
	}
	for (uint16_t usage = 1U; usage <= REMAPPR_KBD_USAGE_MAX; usage++) {
		const uint8_t byte = (uint8_t)(1U + (usage >> 3));
		const uint8_t m = (uint8_t)BIT(usage & 0x7U);

		if (((st->kbd[byte] ^ kbd[byte]) & m) == 0U) {
			continue;
		}
		ev->input_id = usage;
		ev->pressed = (kbd[byte] & m) != 0U;
		emit(ev, user);
	}
	memcpy(st->kbd, kbd, sizeof(st->kbd));
}

/* MOTION or SCROLL records, i8 a half each, until the report's sum is out. */
static void emit_pair(uint8_t kind, int32_t hi, int32_t lo, remappr_peer_input_emit_cb emit,
		      struct remappr_input_event *ev, void *user)
{
	while (hi != 0 || lo != 0) {
		(void)remappr_input_pair_pack(kind, &hi, &lo, ev);
		emit(ev, user);
	}
}

/* Motion first, then the buttons: a drag's motion lands before its release. */
static void emit_mouse(struct remappr_peer_input *st, const struct remappr_radio_mouse *m,
		       remappr_peer_input_emit_cb emit, struct remappr_input_event *ev, void *user)
{
	emit_pair(REMAPPR_INPUT_MOTION, m->dx, m->dy, emit, ev, user);
	emit_pair(REMAPPR_INPUT_SCROLL, m->wheel, m->hwheel, emit, ev, user);

	const uint8_t diff = (uint8_t)(st->buttons ^ m->buttons);

	ev->kind = REMAPPR_INPUT_POINTER;
	for (uint8_t b = 0U; b <= REMAPPR_MOUSE_BUTTON_MAX; b++) {
		if ((diff & BIT(b)) == 0U) {
			continue;
		}
		ev->input_id = (uint16_t)((REMAPPR_MOUSE_KEY << 8) | b);
		ev->pressed = (m->buttons & BIT(b)) != 0U;
		emit(ev, user);
	}
	st->buttons = m->buttons;
}

/* Consumer and system control are full state: the one usage held, 0 for none. */
static void emit_usage(uint8_t kind, uint16_t *held, uint16_t usage,
		       remappr_peer_input_emit_cb emit, struct remappr_input_event *ev, void *user)
{
	if (*held == usage) {
		return;
	}
	ev->kind = kind;
	ev->input_id = usage;
	ev->pressed = usage != 0U;
	emit(ev, user);
	*held = usage;
}

void remappr_peer_input_diff(struct remappr_peer_input *st, uint16_t member, int actions,
			     const struct remappr_hub_out *out, uint16_t timestamp,
			     remappr_peer_input_emit_cb emit, void *user)
{
	struct remappr_input_event ev = {.src = (uint8_t)member, .timestamp = timestamp};

	if (member != st->member) {
		/* A new (or no) member holds nothing yet: everything it holds is new. */
		*st = (struct remappr_peer_input){.member = member};
	}
	if (member == 0U) {
		return; /* not joined: the node bus would drop it anyway */
	}
	if ((actions & REMAPPR_HUB_ACT_KBD_REPORT) != 0) {
		emit_kbd(st, out->kbd, emit, &ev, user);
	}
	if ((actions & REMAPPR_HUB_ACT_CONSUMER) != 0) {
		emit_usage(REMAPPR_INPUT_CONSUMER, &st->consumer, out->consumer, emit, &ev, user);
	}
	if ((actions & REMAPPR_HUB_ACT_SYSTEM) != 0) {
		emit_usage(REMAPPR_INPUT_SYSCTRL, &st->system, out->system, emit, &ev, user);
	}
	if ((actions & REMAPPR_HUB_ACT_MOUSE_REPORT) != 0) {
		emit_mouse(st, &out->mouse, emit, &ev, user);
	}
}

uint16_t remappr_peer_input_stamp(uint32_t cluster_now_us, uint16_t age_us)
{
	/* The node bus's 16 µs capture stamp (§23); 0 would read as "no stamp". */
	const uint16_t ts = (uint16_t)(((cluster_now_us - age_us) / 16U) & 0xFFFFU);

	return (ts == 0U) ? 1U : ts;
}

/* ---- mini-hub glue ------------------------------------------------------------ */

static struct remappr_peer_input rx_state; /* mini-hub thread only */
static uint32_t rx_dropped;

static void to_node_bus(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);
	if (remappr_node_bus_esb_input(ev) != 0) {
		/* shortcut: a dropped edge stays lost (the diff has moved on); add a
		 * full-state resync if HIL ever shows this. */
		rx_dropped++;
		LOG_WRN("peer input: node-bus queue full, %u events lost", rx_dropped);
	}
}

void remappr_peer_input_rx(int actions, const struct remappr_hub_out *out)
{
	const uint16_t ts = remappr_peer_input_stamp(remappr_node_bus_cluster_now_us(), out->age_us);

	remappr_peer_input_diff(&rx_state, remappr_node_bus_esb_member(), actions, out, ts,
				to_node_bus, NULL);
}
