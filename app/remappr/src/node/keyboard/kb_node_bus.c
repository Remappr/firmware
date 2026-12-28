/*
 * Remappr keyboard_node — the keyboard's side of the node bus (P7 universal node).
 *
 * The universal firmware runs on every node; the node's RUNTIME role
 * (remappr_node_bus_is_main — config-blob role, election, failover) picks what is
 * live. What a member resolves itself (mode B) is the coordinator service's
 * (subsys/remappr/cluster/cluster_coord.c), and so are which way this node's own
 * reports go and where a member's raw positions land (cluster_place.c). Here is what
 * needs a keyboard:
 *
 *   follower:    on a §N4c mode-A link its raw positions are forwarded, for the
 *                coordinator to resolve.
 *   coordinator: a mode-A member's keys, encoder detents and sliders go through the
 *                whole-cluster keymap on this node's engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <string.h>

#include "kb_internal.h"
#include "node_input.h"

#if defined(CONFIG_REMAPPR_NODE_BUS) && defined(CONFIG_REMAPPR_HID) &&          \
	defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/cluster_coord.h>
#include <remappr/cluster_fwd.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/slider.h>

LOG_MODULE_REGISTER(kb_node_bus, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
/* A member's §F pointer edge: the pointer state belongs to the run loop. */
void remappr_coord_post(int32_t edge)
{
	const struct node_input_event kev = {
		.route = NODE_INPUT_REMOTE,
		.code = REMAPPR_KB_POINTER_CODE,
		.value = edge,
	};

	if (k_msgq_put(&node_input_msgq, &kev, K_NO_WAIT) != 0) {
		LOG_WRN("input queue full, dropping remote pointer edge");
	}
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c self-describing join: mode-A forwards a flat engine POSITION (not a row/col
 * pair), so what matters is the span: rows x cols covers exactly KB_NUM_POSITIONS for
 * any board up to 255 positions, and rounds up past that (they are u8) — an
 * over-declared span only reserves a few spare cluster cells, and the engine still
 * bounds-checks every resolved position against its keymap. */
void remappr_coord_own_inputs(struct remappr_coord_inputs *out)
{
	*out = (struct remappr_coord_inputs){
		.positions = KB_NUM_POSITIONS,
		.rows = KB_GEOM_ROWS,
		.cols = KB_GEOM_COLS,
		.encoders = kb_num_encoders(),
		.sliders = remappr_slider_local_count(),
	};
}

/* A mode-A member's input, already at its place in the cluster. The engine is
 * single-threaded on the run loop, so marshal through the input queue (thread-safe)
 * rather than touch it here; node_input_remote() maps the code back. */
static void kb_queue_raw(uint16_t code, int32_t value, uint32_t time_us)
{
	const struct node_input_event kev = {
		.route = NODE_INPUT_REMOTE,
		.code = code,
		.value = value,
		.time_us = time_us,
	};

	if (k_msgq_put(&node_input_msgq, &kev, K_NO_WAIT) != 0) {
		LOG_WRN("mode-A: input queue full, dropping 0x%04x", code);
	}
}

void remappr_coord_position(uint16_t pos, bool pressed, uint32_t time_us)
{
	kb_queue_raw((uint16_t)(REMAPPR_KB_CLUSTER_POS_BASE + pos), pressed ? 1 : 0, time_us);
}

void remappr_coord_encoder(uint8_t index, bool clockwise, uint32_t time_us)
{
	kb_queue_raw((uint16_t)(REMAPPR_KB_CLUSTER_ENCODER_BASE + index),
		     clockwise ? REMAPPR_ENCODER_DIR_CW : REMAPPR_ENCODER_DIR_CCW, time_us);
}

void remappr_coord_slider(uint8_t index, uint8_t to, uint32_t time_us)
{
	kb_queue_raw((uint16_t)(REMAPPR_KB_SLIDER_BASE + index), to, time_us);
}

/* Follower side: the forwarder (subsys/remappr/cluster/cluster_fwd.c) sends the
 * resolved report (mode B). §N4c mode A's raw positions are this keyboard's
 * own: the edges the bus refused, with the state each was to carry, stay here
 * behind the forwarder's raw_retry/raw_clear hooks. No "sent" cache here —
 * only refused edges are remembered, so a stale entry can never suppress a
 * later press. */
#define KB_POS_BYTES DIV_ROUND_UP(KB_NUM_POSITIONS, 8)
static uint8_t kb_pos_pending[KB_POS_BYTES];
static uint8_t kb_pos_pending_down[KB_POS_BYTES];

bool remappr_cluster_fwd_raw_retry(void)
{
	for (uint16_t pos = 0U; pos < KB_NUM_POSITIONS; pos++) {
		uint8_t m = (uint8_t)BIT(pos & 0x7U);

		if ((kb_pos_pending[pos >> 3] & m) == 0U) {
			continue;
		}
		if (!remappr_cluster_fwd_submit(REMAPPR_INPUT_KEY, pos,
						(kb_pos_pending_down[pos >> 3] & m) != 0U, 0U)) {
			return false; /* still not accepted: keep order, retry next tick */
		}
		kb_pos_pending[pos >> 3] &= (uint8_t)~m;
	}
	return true;
}

void remappr_cluster_fwd_raw_clear(void)
{
	memset(kb_pos_pending, 0, sizeof(kb_pos_pending));
}

void kb_node_bus_forward_position(uint16_t pos, bool pressed, uint32_t time_us)
{
	if (pos >= KB_NUM_POSITIONS) {
		return;
	}

	uint8_t m = (uint8_t)BIT(pos & 0x7U);

	if ((kb_pos_pending[pos >> 3] & m) != 0U) {
		/* The opposite edge never went out: the two cancel, and the
		 * coordinator's view (the state before both) is already right. */
		if (((kb_pos_pending_down[pos >> 3] & m) != 0U) != pressed) {
			kb_pos_pending[pos >> 3] &= (uint8_t)~m;
		}
		return;
	}
	/* Stamped with its capture time: an edge that waited in the run loop (or
	 * queued behind others) still reaches the coordinator timed from the press.
	 * Both clocks are free-running u32 µs, so the age is a modular difference.
	 * A refused edge goes out later, from the retry, stamped when it is sent. */
	uint32_t age_us = (time_us != 0U) ? (uint32_t)(now_us() - time_us) : 0U;

	if (!remappr_cluster_fwd_submit(REMAPPR_INPUT_KEY, pos, pressed, age_us)) {
		kb_pos_pending[pos >> 3] |= m;
		WRITE_BIT(kb_pos_pending_down[pos >> 3], pos & 0x7U, pressed);
		remappr_cluster_fwd_mark_dirty();
	}
}
#endif

int kb_node_bus_start(void)
{
	int err = remappr_node_bus_init();

	if (err) {
		return err; /* node_links_start() logs it */
	}

	/* In either role: a leaf follower simply never receives remote input. */
	remappr_coord_start();

	LOG_INF("node_bus: runtime-role HID glue armed (role=%s)",
		remappr_node_bus_is_main() ? "coordinator" : "follower");
	return 0;
}

#endif /* CONFIG_REMAPPR_NODE_BUS && CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
