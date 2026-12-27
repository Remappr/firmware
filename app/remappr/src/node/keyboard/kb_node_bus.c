/*
 * Remappr keyboard_node — the keyboard's side of the node bus (P7 universal node).
 *
 * The universal firmware runs on every node; the node's RUNTIME role
 * (remappr_node_bus_is_main — config-blob role, election, failover) picks what is
 * live. What a member resolves itself (mode B) is the coordinator service's
 * (subsys/remappr/cluster/cluster_coord.c), and so is which way this node's own
 * reports go. Here is what needs a keyboard:
 *
 *   follower:    on a §N4c mode-A link its raw positions are forwarded, for the
 *                coordinator to resolve.
 *   coordinator: a mode-A member's keys, encoder detents and sliders are resolved
 *                through the whole-cluster keymap on this node's engine.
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
#include <remappr/hid.h>
#include <remappr/slider.h> /* cluster slider space */
#include <remappr/hid_report.h>
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
#include <remappr/config_blob.h> /* §N4c mode-A: cluster find/resolve + UID_MAX */
#include <remappr/cluster_id.h>  /* REMAPPR_SIDE_NONE */
#endif
#if defined(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h> /* a member's side (§5.3) */
#endif

LOG_MODULE_REGISTER(kb_node_bus, LOG_LEVEL_INF);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A coordinator RX. A follower that negotiated CAP_POSITION forwards raw
 * physical positions instead of resolved HID, and the coordinator resolves them
 * against the whole-cluster keymap. Membership in the node-bus dispatch
 * (remappr_node_bus_src_uid) IS the per-source mode-A signal — it is populated only
 * for CAP_POSITION followers at join — so for a mode-B / unknown source
 * remappr_coord_raw_input() returns false, and the coordinator merges the resolved
 * usage. True covers a §5.2 drop too. */

/* Per-reason mode-A drop counters (§5.2): a source absent from the cluster map
 * (NO_NODE — e.g. a mode-A follower not in TBL_CLUSTER, or a relayed descendant
 * whose UID never reached the coordinator) or a position past the follower's
 * declared rows*cols (OOB). Written on the node_bus RX thread; read for
 * GET_CLUSTER_DIAG (kb_cluster_modea_drops). A u32 read/write is atomic on every
 * target, and these are diagnostics — a torn count is harmless, so no lock. */
static uint32_t kb_modea_drop_no_node;
static uint32_t kb_modea_drop_oob;

void kb_cluster_modea_drops(uint32_t *no_node, uint32_t *oob)
{
	if (no_node != NULL) {
		*no_node = kb_modea_drop_no_node;
	}
	if (oob != NULL) {
		*oob = kb_modea_drop_oob;
	}
}

/* Capture time (µs, local now_us() domain) for a forwarded mode-A event. The
 * follower stamps in the root-clock (cycle counter) domain, which is NOT this
 * node's now_us() (uptime) domain, so we can't use the stamp as an absolute time.
 * Instead take its AGE — how long ago it was pressed, a domain-free duration
 * (root-now minus stamp) — and subtract that from now_us(). That both lands the
 * event in the engine's own clock and folds in the real transport latency, so a
 * key that took a few ms to arrive is timed from its press, not its arrival.
 * ts16 == 0 (unstamped: mode-B / pre-sync) → 0, and the run loop uses now_us(). */
static uint32_t kb_modea_capture_us(uint16_t ts16)
{
	if (ts16 == 0U) {
		return 0U;
	}
	uint32_t age = remappr_input_event_age_us(
		ts16, remappr_node_bus_cluster_now_us());
	/* Both clocks are free-running u32 µs that wrap (~71.6 min), so this is a
	 * plain modular difference — never a `now > age` comparison, which breaks
	 * at the wrap; the engine compares times wrap-safely. 0 is the "unstamped"
	 * sentinel in node_input_event, so an exact 0 is nudged to 1 µs. */
	uint32_t t = (uint32_t)(now_us() - age);

	return (t != 0U) ? t : 1U;
}

/* §N4c departure observer (node_bus thread): a placed follower is gone for good,
 * so its cluster range returns to the pool. The map is read on this same thread
 * (the mode-A RX resolve below), so no lock is needed. */
static void kb_cluster_on_departed(const uint8_t *uid, uint8_t uid_len, void *user)
{
	ARG_UNUSED(user);
	kb_cluster_release(uid, uid_len);
}

/* The slider count source @p src declared in its HELLO, 0 when none. */
static uint8_t kb_src_sliders(uint8_t src)
{
	uint8_t n = 0U;

	(void)remappr_node_bus_src_sliders(src, &n);
	return n;
}

/* The side a follower's HELLO reported, REMAPPR_SIDE_NONE when unknown. */
static uint8_t kb_src_side(uint16_t src)
{
#if defined(CONFIG_REMAPPR_CLUSTER)
	return remappr_cluster_member_side(src);
#else
	ARG_UNUSED(src);
	return REMAPPR_SIDE_NONE;
#endif
}

static bool kb_coordinator_apply_mode_a(const struct remappr_input_event *ev)
{
	const struct remappr_cluster_config *cc = kb_cluster_config();
	uint8_t uid[REMAPPR_CLUSTER_UID_MAX];
	uint8_t uid_len = 0U;

	if (cc == NULL || !remappr_node_bus_src_uid(ev->src, uid, &uid_len)) {
		return false; /* no cluster map, or a mode-B / unknown source */
	}

	/* ev->input_id is the follower's local matrix position (mode A). Resolve it to
	 * its absolute whole-cluster position via the cached UID -> cluster node. */
	uint16_t abs_pos = 0U;
	enum remappr_cluster_resolve_status st = remappr_cluster_resolve_node(
		remappr_cluster_find(cc, uid, uid_len), ev->input_id, &abs_pos);

	if (st == REMAPPR_CLUSTER_RESOLVE_NO_NODE) {
		/* §N4c self-describing join: the map does not mention this follower, but
		 * the follower described itself at join. Place it now — a hot-plugged
		 * node earns a cluster range from what it declared, with no coordinator
		 * config — and resolve again against the map it is now in. */
		uint8_t rows = 0, cols = 0;
		uint16_t enc = 0, ptr = 0;

		if (remappr_node_bus_src_geometry(ev->src, &rows, &cols, &enc, &ptr) &&
		    kb_cluster_place(uid, uid_len, rows, cols, enc, kb_src_sliders(ev->src),
				     kb_src_side(ev->src))) {
			st = remappr_cluster_resolve_node(
				remappr_cluster_find(kb_cluster_config(), uid, uid_len),
				ev->input_id, &abs_pos);
		}
	}

	if (st != REMAPPR_CLUSTER_RESOLVE_OK) {
		/* §5.2 drop: source absent from the map (NO_NODE) or a position past its
		 * declared rows*cols (OOB). Count per reason (surfaced via GET_CLUSTER_DIAG)
		 * and log for bench visibility. */
		if (st == REMAPPR_CLUSTER_RESOLVE_OOB) {
			kb_modea_drop_oob++;
		} else {
			kb_modea_drop_no_node++;
			/* NO_NODE = an unmapped / hot-plugged follower this coordinator
			 * cannot place. Rather than leave its keys dead, retract mode A
			 * cluster-wide so every follower self-resolves to HID (mode B,
			 * zero coordinator config). Idempotent; re-HELLOs the change. */
			(void)remappr_node_bus_retract_position();
		}
		LOG_DBG("mode-A drop (%s): src %u local-pos %u",
			st == REMAPPR_CLUSTER_RESOLVE_OOB ? "OOB" : "NO_NODE",
			ev->src, ev->input_id);
		return true;
	}

	/* Feed the absolute position to THIS node's engine as if it were a local key —
	 * the coordinator resolves the whole-cluster keymap. The RX sink runs on the
	 * node_bus thread while the engine is single-threaded on the run-loop thread,
	 * so marshal through the input queue (thread-safe) rather than touch the
	 * engine here; node_input_remote() maps it back and posts it. */
	struct node_input_event kev = {
		.route = NODE_INPUT_REMOTE,
		.code = (uint16_t)(REMAPPR_KB_CLUSTER_POS_BASE + abs_pos),
		.value = ev->pressed ? 1 : 0,
		.time_us = kb_modea_capture_us(ev->timestamp),
	};

	if (k_msgq_put(&node_input_msgq, &kev, K_NO_WAIT) != 0) {
		LOG_WRN("mode-A: input queue full, dropping cluster pos %u", abs_pos);
	} else {
		LOG_DBG("mode-A: src %u local-pos %u -> cluster pos %u %s", ev->src,
			ev->input_id, abs_pos, ev->pressed ? "down" : "up");
	}
	return true;
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A encoder: map a follower's local encoder index into the cluster
 * encoder space and queue the detent for the run loop, which fires this node's
 * encoder table. Mirrors kb_coordinator_apply_mode_a for keys — same source
 * lookup, same marshalling through the input queue (the RX sink runs on the
 * node_bus thread, the engine on the run-loop thread).
 *
 * @return true when the event was handled as mode A (including a drop). */
static bool kb_coordinator_apply_mode_a_encoder(const struct remappr_input_event *ev)
{
	const struct remappr_cluster_config *cc = kb_cluster_config();
	uint8_t uid[REMAPPR_CLUSTER_UID_MAX];
	uint8_t uid_len = 0U;

	if (cc == NULL || !remappr_node_bus_src_uid(ev->src, uid, &uid_len)) {
		return false; /* no cluster map, or a mode-B / unknown source */
	}

	uint16_t abs_index = 0U;

	if (remappr_cluster_resolve_encoder(remappr_cluster_find(cc, uid, uid_len),
					    ev->input_id, &abs_index) !=
	    REMAPPR_CLUSTER_RESOLVE_OK ||
	    abs_index > UINT8_MAX) {
		/* An unplaced source, or an index outside the engine's u8 encoder
		 * space. Counted with the key drops — same cause, same diagnostic. */
		kb_modea_drop_no_node++;
		LOG_DBG("mode-A encoder drop: src %u local-index %u", ev->src,
			ev->input_id);
		return true;
	}

	struct node_input_event kev = {
		.route = NODE_INPUT_REMOTE,
		.code = (uint16_t)(REMAPPR_KB_CLUSTER_ENCODER_BASE + abs_index),
		.value = ev->pressed ? REMAPPR_ENCODER_DIR_CW : REMAPPR_ENCODER_DIR_CCW,
		.time_us = kb_modea_capture_us(ev->timestamp),
	};

	if (k_msgq_put(&node_input_msgq, &kev, K_NO_WAIT) != 0) {
		LOG_WRN("mode-A: input queue full, dropping encoder %u", abs_index);
	} else {
		LOG_DBG("mode-A: src %u encoder %u -> cluster encoder %u %s", ev->src,
			ev->input_id, abs_index, ev->pressed ? "CW" : "CCW");
	}
	return true;
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A slider (slider cluster proposal A1): the follower's slider rank
 * (input_id low byte) to its cluster slider index, the position (high byte)
 * queued for the run loop, which applies it through the config like a local
 * move. A node mapped statically, or whose first event is a slider, gets its
 * slider range from its HELLO count here.
 *
 * @return true when the event was handled as mode A (including a drop). */
static bool kb_coordinator_apply_mode_a_slider(const struct remappr_input_event *ev)
{
	const struct remappr_cluster_config *cc = kb_cluster_config();
	uint8_t uid[REMAPPR_CLUSTER_UID_MAX];
	uint8_t uid_len = 0U;

	if (cc == NULL || !remappr_node_bus_src_uid(ev->src, uid, &uid_len)) {
		return false; /* no cluster map, or a mode-B / unknown source */
	}

	struct remappr_cluster_node *node =
		(struct remappr_cluster_node *)remappr_cluster_find(cc, uid, uid_len);

	if (node != NULL && node->slider_count == 0U) {
		(void)kb_cluster_place_sliders(node, kb_src_sliders(ev->src),
					       kb_src_side(ev->src));
	}

	uint8_t abs = 0U;

	if (remappr_cluster_resolve_slider(node, (uint8_t)(ev->input_id & 0xFFU), &abs) !=
	    REMAPPR_CLUSTER_RESOLVE_OK) {
		kb_modea_drop_no_node++;
		LOG_DBG("mode-A slider drop: src %u slider %u", ev->src, ev->input_id & 0xFFU);
		return true;
	}

	struct node_input_event kev = {
		.route = NODE_INPUT_REMOTE,
		.code = (uint16_t)(REMAPPR_KB_SLIDER_BASE + abs),
		.value = (int32_t)(ev->input_id >> 8),
		.time_us = kb_modea_capture_us(ev->timestamp),
	};

	if (k_msgq_put(&node_input_msgq, &kev, K_NO_WAIT) != 0) {
		LOG_WRN("mode-A: input queue full, dropping slider %u", abs);
	}
	return true;
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* Run a mode-A resolve under the cluster lock: a COMMIT on the main loop may be
 * re-decoding the map this thread reads. */
static bool kb_mode_a_locked(bool (*resolve)(const struct remappr_input_event *ev),
			     const struct remappr_input_event *ev)
{
	kb_cluster_lock();
	const bool handled = resolve(ev);

	kb_cluster_unlock();
	return handled;
}

bool remappr_coord_raw_input(const struct remappr_input_event *ev)
{
	switch (ev->kind) {
	case REMAPPR_INPUT_KEY:
		return kb_mode_a_locked(kb_coordinator_apply_mode_a, ev);
	case REMAPPR_INPUT_ENCODER:
		/* input_id is the follower's LOCAL encoder index (§4a) */
		return kb_mode_a_locked(kb_coordinator_apply_mode_a_encoder, ev);
	default:
		return kb_mode_a_locked(kb_coordinator_apply_mode_a_slider, ev);
	}
}
#endif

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

/* Applied exactly as a local binding would be, so held motion repeats on this
 * node's tick. */
void remappr_coord_pointer_action(uint8_t op, uint8_t code, bool pressed)
{
	kb_pointer_action(op, code, pressed, 0U);
}
#endif

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c self-describing join: tell peers how much key space this node owns, so
	 * a coordinator can place it without a per-follower entry. Mode-A forwards a
	 * flat engine POSITION (not a row/col pair), so what matters is the span: the
	 * factors below cover exactly KB_NUM_POSITIONS for any board up to 255
	 * positions, and round up past that (rows/cols are u8) — an over-declared span
	 * only reserves a few spare cluster cells, and the engine still bounds-checks
	 * every resolved position against its keymap. */
	{
		(void)remappr_node_bus_set_geometry(KB_GEOM_ROWS, KB_GEOM_COLS,
						    kb_num_encoders(), 0);
		/* Slider cluster proposal A2: our sliders, for a coordinator to place. */
		(void)remappr_node_bus_set_sliders(remappr_slider_local_count());
	}

	/* §N4c: hand a departed follower's cluster range back to the pool, so a
	 * coordinator that outlives several module swaps still has space to place
	 * the next arrival. */
	remappr_node_bus_set_departed_cb(kb_cluster_on_departed, NULL);
#endif

	LOG_INF("node_bus: runtime-role HID glue armed (role=%s)",
		remappr_node_bus_is_main() ? "coordinator" : "follower");
	return 0;
}

#endif /* CONFIG_REMAPPR_NODE_BUS && CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
