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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
#include <remappr/config_blob.h> /* §N4c mode-A: cluster find/resolve + UID_MAX */
#endif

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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A coordinator RX. A follower that negotiated CAP_POSITION forwards raw
 * physical positions instead of resolved HID, and the coordinator resolves them
 * against the whole-cluster keymap. Membership in the node-bus dispatch
 * (remappr_node_bus_src_uid) IS the per-source mode-A signal — it is populated only
 * for CAP_POSITION followers at join — so a mode-B / unknown source returns false
 * and falls through to the resolved-HID merge.
 *
 * @return true when @p ev is a mode-A event (resolved + fed to the engine, or a
 * §5.2 drop); false to let the mode-B path handle it. */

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
		ts16, remappr_node_bus_cluster_now_ms());
	uint32_t now = now_us();

	return age < now ? now - age : now; /* clamp: never before boot */
}

/* §N4c departure observer (node_bus thread): a placed follower is gone for good,
 * so its cluster range returns to the pool. The map is read on this same thread
 * (the mode-A RX resolve below), so no lock is needed. */
static void kb_cluster_on_departed(const uint8_t *uid, uint8_t uid_len, void *user)
{
	ARG_UNUSED(user);
	kb_cluster_release(uid, uid_len);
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
		    kb_cluster_place(uid, uid_len, rows, cols, enc, ptr)) {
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
	 * so marshal through kb_msgq (thread-safe) rather than touch the engine here;
	 * kb_run_loop maps REMAPPR_KB_CLUSTER_POS_BASE + pos back and posts it. */
	struct kb_event kev = {
		.code = (uint16_t)(REMAPPR_KB_CLUSTER_POS_BASE + abs_pos),
		.value = ev->pressed ? 1 : 0,
		.time_us = kb_modea_capture_us(ev->timestamp),
	};

	if (k_msgq_put(&kb_msgq, &kev, K_NO_WAIT) != 0) {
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
 * lookup, same marshalling through kb_msgq (the RX sink runs on the node_bus
 * thread, the engine on the run-loop thread).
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

	struct kb_event kev = {
		.code = (uint16_t)(REMAPPR_KB_ENCODER_BASE + abs_index),
		.value = ev->pressed ? REMAPPR_ENCODER_DIR_CW : REMAPPR_ENCODER_DIR_CCW,
		.time_us = kb_modea_capture_us(ev->timestamp),
	};

	if (k_msgq_put(&kb_msgq, &kev, K_NO_WAIT) != 0) {
		LOG_WRN("mode-A: input queue full, dropping encoder %u", abs_index);
	} else {
		LOG_DBG("mode-A: src %u encoder %u -> cluster encoder %u %s", ev->src,
			ev->input_id, abs_index, ev->pressed ? "CW" : "CCW");
	}
	return true;
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

static void kb_on_remote_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);

	switch (ev->kind) {
	case REMAPPR_INPUT_KEY:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* mode-A source: input_id is a raw position resolved through the cluster
		 * keymap on this node's engine. mode-B falls through to the HID merge. */
		if (kb_coordinator_apply_mode_a(ev)) {
			break;
		}
#endif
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
	case REMAPPR_INPUT_SYSCTRL:
		/* Full-state GD System Control usage: input_id carries it, 0 on release. */
		kb_coordinator_apply_remote_sysctrl(ev->input_id);
		LOG_INF("remote sysctrl usage 0x%04x %s (node %u)", ev->input_id,
			ev->pressed ? "down" : "up", ev->src);
		break;
	case REMAPPR_INPUT_ENCODER:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* mode-A source: input_id is the follower's LOCAL encoder index,
		 * resolved through the cluster encoder space so it fires this node's
		 * whole-cluster encoder table (§4a). */
		if (kb_coordinator_apply_mode_a_encoder(ev)) {
			break;
		}
#endif
		/* mode B resolves a detent to key/consumer usages on the follower, so
		 * a raw encoder event from a mode-B link is not something to apply. */
		return;
	case REMAPPR_INPUT_POINTER:
		/* §F pointer action from a follower: input_id packs the op and its
		 * button/direction code, the edge rides `pressed`. Applied exactly as
		 * a local binding would be — the coordinator owns the pointer state
		 * and the host link, so held motion repeats on ITS tick. */
		kb_pointer_action((uint8_t)(ev->input_id >> 8),
				  (uint8_t)(ev->input_id & 0xFFU), ev->pressed, 0U);
		LOG_INF("remote pointer op %u code %u %s (node %u)",
			(unsigned int)(ev->input_id >> 8),
			(unsigned int)(ev->input_id & 0xFFU),
			ev->pressed ? "down" : "up", ev->src);
		break;
	default:
		return; /* slider / touch / joystick kinds are reserved */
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

void kb_node_bus_forward_pointer(uint8_t op, uint8_t code, bool pressed)
{
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_POINTER,
		.pressed = pressed,
		.seq = kb_fwd_seq++ & 0x7,
		/* (logical_id << 8) | local_index, the documented input_id shape:
		 * the pointer op is the logical id, its button/direction the index. */
		.input_id = (uint16_t)(((uint16_t)op << 8) | code),
	};

	(void)remappr_node_bus_submit_input(&ev);
	LOG_INF("forward pointer op %u code %u %s upstream", op, code,
		pressed ? "down" : "up");
}

void kb_node_bus_reset_forward(void)
{
	atomic_set(&kb_fwd_reset, 1);
}

void kb_node_bus_forward(const struct remappr_kbd_state *state)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: this follower forwards RAW positions from the run loop (the
	 * coordinator resolves the whole-cluster keymap), so its locally-resolved
	 * report is NOT forwarded — the local engine ran only to stay ready for a
	 * standalone (parent-loss) fallback to its own keymap. */
	if (remappr_node_bus_position_mode_active()) {
		return;
	}
#endif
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
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: consumer usages are resolved by the coordinator from the raw
	 * position too, so a mode-A follower does not forward its locally-resolved
	 * consumer key (same rationale as kb_node_bus_forward). */
	if (remappr_node_bus_position_mode_active()) {
		return;
	}
#endif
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

/* Same as the consumer path for a GD System Control usage (power/sleep/wake).
 * The follower has no host link of its own, so without this a &syscontrol key on
 * a follower module does nothing at all — the limit noted in the sysctrl-sink
 * fix. The sysctrl callback is full-state per edge (usage on press, 0 on
 * release), so no diffing is needed. */
void kb_node_bus_forward_sysctrl(uint16_t usage)
{
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: the coordinator resolves this node's positions itself, so a
	 * mode-A follower must not also forward its locally-resolved usage. */
	if (remappr_node_bus_position_mode_active()) {
		return;
	}
#endif
	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_SYSCTRL,
		.pressed = (usage != 0U),
		.seq = kb_fwd_seq++ & 0x7,
		.input_id = usage,
	};

	(void)remappr_node_bus_submit_input(&ev);
	LOG_INF("forward sysctrl usage 0x%04x %s upstream", usage,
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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c self-describing join: tell peers how much key space this node owns, so
	 * a coordinator can place it without a per-follower entry. Mode-A forwards a
	 * flat engine POSITION (not a row/col pair), so what matters is the span: the
	 * factors below cover exactly KB_NUM_POSITIONS for any board up to 255
	 * positions, and round up past that (rows/cols are u8) — an over-declared span
	 * only reserves a few spare cluster cells, and the engine still bounds-checks
	 * every resolved position against its keymap. */
	{
		const uint8_t cols = (uint8_t)(KB_NUM_POSITIONS < 255 ? KB_NUM_POSITIONS
								      : 255);
		const uint8_t rows = (uint8_t)DIV_ROUND_UP(KB_NUM_POSITIONS,
							   cols > 0 ? cols : 1);

		(void)remappr_node_bus_set_geometry(rows, cols, KB_NUM_ENCODERS, 0);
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
