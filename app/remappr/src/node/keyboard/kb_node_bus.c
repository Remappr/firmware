/*
 * Remappr keyboard_node — node-bus HID forwarding (P7 universal node).
 *
 * The universal firmware runs on every node and both halves below compile in
 * every node-bus build; the node's RUNTIME role (remappr_node_bus_is_main —
 * config-blob role, election, failover) picks which one is live:
 *
 *   follower:    it has no local host, so its engine's settled keyboard report
 *                is forwarded UPSTREAM over the node bus as per-key input events
 *                (mode B: the resolved HID usage in input_id), or — on a §N4c
 *                mode-A link — its raw positions/encoder detents are forwarded
 *                for the coordinator to resolve.
 *   coordinator: a follower's forwarded event arrives on the input sink and is
 *                merged with this node's own report onto the active host link
 *                (mode B), or resolved through the whole-cluster keymap (mode A).
 *
 * Keyboard usages, modifiers (0xE0..0xE7), consumer, system-control, §F pointer
 * edges and (mode A) encoder detents are forwarded.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <string.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_NODE_BUS) && defined(CONFIG_REMAPPR_HID) &&          \
	defined(CONFIG_REMAPPR_BEHAVIOR)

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
#include <remappr/cluster.h> /* a member's side (§5.3), latency record (§5.10) */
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
		ts16, remappr_node_bus_cluster_now_us());
	/* Both clocks are free-running u32 µs that wrap (~71.6 min), so this is a
	 * plain modular difference — never a `now > age` comparison, which breaks
	 * at the wrap; the engine compares times wrap-safely. 0 is the "unstamped"
	 * sentinel in kb_event, so an exact 0 is nudged to 1 µs. */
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
		.code = (uint16_t)(REMAPPR_KB_CLUSTER_ENCODER_BASE + abs_index),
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

	struct kb_event kev = {
		.code = (uint16_t)(REMAPPR_KB_SLIDER_BASE + abs),
		.value = (int32_t)(ev->input_id >> 8),
		.time_us = kb_modea_capture_us(ev->timestamp),
	};

	if (k_msgq_put(&kb_msgq, &kev, K_NO_WAIT) != 0) {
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
#endif

static void kb_on_remote_input(const struct remappr_input_event *ev, void *user)
{
	ARG_UNUSED(user);
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
	/* §11.1: the member's capture → arrival latency, from its root-time stamp. */
	if (ev->timestamp != 0U) {
		remappr_cluster_latency_record(
			ev->src, remappr_input_event_age_us(ev->timestamp,
							    remappr_node_bus_cluster_now_us()));
	}
#endif

	switch (ev->kind) {
	case REMAPPR_INPUT_KEY:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* mode-A source: input_id is a raw position resolved through the cluster
		 * keymap on this node's engine. mode-B falls through to the HID merge. */
		if (kb_mode_a_locked(kb_coordinator_apply_mode_a, ev)) {
			break;
		}
#endif
		kb_coordinator_apply_remote(ev->src, (uint8_t)ev->input_id, ev->pressed);
		LOG_DBG("remote HID usage 0x%02x %s (node %u)",
			(uint8_t)ev->input_id, ev->pressed ? "down" : "up",
			ev->src);
		break;
	case REMAPPR_INPUT_CONSUMER:
		/* Full-state Consumer usage: input_id carries it, 0 on release. */
		kb_coordinator_apply_remote_consumer(ev->src, ev->input_id);
		LOG_DBG("remote consumer usage 0x%04x %s (node %u)", ev->input_id,
			ev->pressed ? "down" : "up", ev->src);
		break;
	case REMAPPR_INPUT_SYSCTRL:
		/* Full-state GD System Control usage: input_id carries it, 0 on release. */
		kb_coordinator_apply_remote_sysctrl(ev->src, ev->input_id);
		LOG_DBG("remote sysctrl usage 0x%04x %s (node %u)", ev->input_id,
			ev->pressed ? "down" : "up", ev->src);
		break;
	case REMAPPR_INPUT_ENCODER:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* mode-A source: input_id is the follower's LOCAL encoder index,
		 * resolved through the cluster encoder space so it fires this node's
		 * whole-cluster encoder table (§4a). */
		if (kb_mode_a_locked(kb_coordinator_apply_mode_a_encoder, ev)) {
			break;
		}
#endif
		/* mode B resolves a detent to key/consumer usages on the follower, so
		 * a raw encoder event from a mode-B link is not something to apply. */
		return;
	case REMAPPR_INPUT_SLIDER:
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* A mode-A follower's slider: through the cluster slider space. */
		if (kb_mode_a_locked(kb_coordinator_apply_mode_a_slider, ev)) {
			break;
		}
#endif
		/* A mode-B follower applies its sliders itself. */
		return;
	case REMAPPR_INPUT_POINTER: {
		/* §F pointer action from a follower: input_id packs the op and its
		 * button/direction code, the edge rides `pressed`. Applied exactly as
		 * a local binding would be — the coordinator owns the pointer state
		 * and the host link, so held motion repeats on ITS tick. That state
		 * belongs to the run-loop thread, so marshal the edge there through
		 * kb_msgq rather than touching it from this (node_bus) thread. */
		struct kb_event kev = {
			.code = REMAPPR_KB_POINTER_CODE,
			.value = KB_POINTER_EVT_PACK(ev->input_id >> 8,
						     ev->input_id & 0xFFU,
						     ev->pressed),
		};

		if (k_msgq_put(&kb_msgq, &kev, K_NO_WAIT) != 0) {
			LOG_WRN("input queue full, dropping remote pointer edge");
		}
		LOG_DBG("remote pointer op %u code %u %s (node %u)",
			(unsigned int)(ev->input_id >> 8),
			(unsigned int)(ev->input_id & 0xFFU),
			ev->pressed ? "down" : "up", ev->src);
		break;
	}
	default:
		return; /* slider / touch / joystick kinds are reserved */
	}
}

/* Follower forward path. The settled state is diffed against what actually went
 * upstream, so only changed keys (edges) go on the wire — and a cache entry is
 * committed only once the bus ACCEPTED its edge. remappr_node_bus_submit_input()
 * refuses (-EAGAIN) until the upstream link is READY, and may report a full TX
 * queue; an edge refused during a (re)join stays pending and the run loop retries
 * it every tick (kb_node_bus_forward_retry), instead of the key being silently
 * "already forwarded" until it is pressed again. Everything here runs on the
 * run-loop (engine) thread. */
static struct remappr_kbd_state kb_fwd_last; /* what the coordinator was sent */
static struct remappr_kbd_state kb_fwd_want; /* the latest settled report     */
static uint16_t kb_fwd_consumer_want, kb_fwd_consumer_sent;
static uint16_t kb_fwd_sysctrl_want, kb_fwd_sysctrl_sent;
static bool kb_fwd_dirty; /* some edge above was refused: retry next tick */
static uint8_t kb_fwd_seq;
/* §N5a: a role change (degrade/rejoin, fired on the node_bus thread) requests a
 * cache re-sync; it is consumed here on the engine thread — the sole writer of
 * the caches — so the reset never races a live forward. */
static atomic_t kb_fwd_reset;

/* Submit one forward edge, captured @p age_us ago (0 = now); the sequence number
 * advances only for an edge the bus accepted, so the wire sequence has no holes.
 * @return true when accepted. */
static bool kb_fwd_submit(uint8_t kind, uint16_t input_id, bool pressed, uint32_t age_us)
{
	struct remappr_input_event ev = {
		.kind = kind,
		.pressed = pressed,
		.seq = kb_fwd_seq & 0x7,
		.input_id = input_id,
	};
	int rc = remappr_node_bus_submit_input_aged(&ev, age_us);

	if (rc != 0) {
		LOG_DBG("forward kind %u id 0x%04x %s refused (%d)", kind, input_id,
			pressed ? "down" : "up", rc);
		return false;
	}
	kb_fwd_seq++;
	return true;
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode A: raw position edges the bus refused, with the state each was to
 * carry. No "sent" cache here — only refused edges are remembered, so a stale
 * entry can never suppress a later press. */
#define KB_POS_BYTES DIV_ROUND_UP(KB_NUM_POSITIONS, 8)
static uint8_t kb_pos_pending[KB_POS_BYTES];
static uint8_t kb_pos_pending_down[KB_POS_BYTES];

static void kb_pos_retry(void)
{
	for (uint16_t pos = 0U; pos < KB_NUM_POSITIONS; pos++) {
		uint8_t m = (uint8_t)BIT(pos & 0x7U);

		if ((kb_pos_pending[pos >> 3] & m) == 0U) {
			continue;
		}
		if (!kb_fwd_submit(REMAPPR_INPUT_KEY, pos,
				   (kb_pos_pending_down[pos >> 3] & m) != 0U, 0U)) {
			kb_fwd_dirty = true;
			return; /* still not accepted: keep order, retry next tick */
		}
		kb_pos_pending[pos >> 3] &= (uint8_t)~m;
	}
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

	if (!kb_fwd_submit(REMAPPR_INPUT_KEY, pos, pressed, age_us)) {
		kb_pos_pending[pos >> 3] |= m;
		WRITE_BIT(kb_pos_pending_down[pos >> 3], pos & 0x7U, pressed);
		kb_fwd_dirty = true;
	}
}
#endif

/* Push every difference between what the coordinator was sent and what this
 * node currently holds; commit each one only once the bus accepts it. */
static void kb_fwd_sync(void)
{
	bool ok = true;

	if (atomic_cas(&kb_fwd_reset, 1, 0)) {
		/* Drop the stale caches so every currently-held key re-emits as a
		 * fresh press upstream after a rejoin (no key silently stuck "already
		 * forwarded" against the old coordinator). */
		kb_fwd_last = (struct remappr_kbd_state){0};
		kb_fwd_consumer_sent = 0U;
		kb_fwd_sysctrl_sent = 0U;
		kb_fwd_seq = 0;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* Refused mode-A edges are stale too: never replay them later. */
		memset(kb_pos_pending, 0, sizeof(kb_pos_pending));
#endif
	}

	kb_fwd_dirty = false;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: this follower forwards RAW positions from the run loop (the
	 * coordinator resolves the whole-cluster keymap), so its locally-resolved
	 * report is NOT forwarded — the local engine ran only to stay ready for a
	 * standalone (parent-loss) fallback to its own keymap. Out of mode A, a
	 * refused raw edge is moot: the resolved path below carries the state. */
	if (remappr_node_bus_position_mode_active()) {
		kb_pos_retry();
		return;
	}
	memset(kb_pos_pending, 0, sizeof(kb_pos_pending));
#endif

	for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
		uint8_t m = (uint8_t)(1U << (usage & 0x7));
		bool now = (kb_fwd_want.bitmap[usage >> 3] & m) != 0;
		bool was = (kb_fwd_last.bitmap[usage >> 3] & m) != 0;

		if (now == was) {
			continue;
		}
		if (!kb_fwd_submit(REMAPPR_INPUT_KEY, usage, now, 0U)) {
			ok = false;
			continue;
		}
		kb_fwd_last.bitmap[usage >> 3] ^= m;
		LOG_DBG("forward HID usage 0x%02x %s upstream", usage,
			now ? "down" : "up");
	}

	/* Modifiers (0xE0..0xE7) live in a separate byte, above the bitmap range,
	 * so the key loop above never sees them. Diff the modifier byte bit-for-bit
	 * and forward each changed bit as an ordinary INPUT_KEY usage (0xE0+bit);
	 * the master folds it back onto its modifier byte with
	 * remappr_kbd_set_modifier_key. Same wire kind, same edge-diff discipline as
	 * the key bitmap — an old master simply drops these usages (as today). */
	uint8_t mod_changed = kb_fwd_want.modifiers ^ kb_fwd_last.modifiers;

	for (uint8_t bit = 0U; bit < 8U; bit++) {
		uint8_t m = (uint8_t)(1U << bit);

		if ((mod_changed & m) == 0U) {
			continue;
		}

		bool now = (kb_fwd_want.modifiers & m) != 0U;
		uint8_t usage = (uint8_t)(REMAPPR_KBD_MODIFIER_USAGE_MIN + bit);

		if (!kb_fwd_submit(REMAPPR_INPUT_KEY, usage, now, 0U)) {
			ok = false;
			continue;
		}
		kb_fwd_last.modifiers ^= m;
		LOG_DBG("forward modifier usage 0x%02x %s upstream", usage,
			now ? "down" : "up");
	}

	/* Consumer / system-control are full-state (usage while held, 0 on release):
	 * send the current value whenever it differs from what went out. */
	if (kb_fwd_consumer_want != kb_fwd_consumer_sent) {
		if (kb_fwd_submit(REMAPPR_INPUT_CONSUMER, kb_fwd_consumer_want,
				  kb_fwd_consumer_want != 0U, 0U)) {
			kb_fwd_consumer_sent = kb_fwd_consumer_want;
		} else {
			ok = false;
		}
	}
	if (kb_fwd_sysctrl_want != kb_fwd_sysctrl_sent) {
		if (kb_fwd_submit(REMAPPR_INPUT_SYSCTRL, kb_fwd_sysctrl_want,
				  kb_fwd_sysctrl_want != 0U, 0U)) {
			kb_fwd_sysctrl_sent = kb_fwd_sysctrl_want;
		} else {
			ok = false;
		}
	}

	kb_fwd_dirty = !ok;
}

void kb_node_bus_forward_retry(void)
{
	/* Only a follower forwards: on the coordinator submit_input() delivers to
	 * its own sink, which would merge this (stale) follower-era state into the
	 * host report as if a remote node had sent it. */
	if (remappr_node_bus_is_main()) {
		return;
	}
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (!kb_uplink_active()) {
		return; /* alone: nothing goes upstream (§5.4) */
	}
#endif
	if (kb_fwd_dirty || atomic_get(&kb_fwd_reset) != 0) {
		kb_fwd_sync();
	}
}

bool kb_node_bus_forward_pending(void)
{
	return !remappr_node_bus_is_main() && kb_positions_forward() &&
	       (kb_fwd_dirty || atomic_get(&kb_fwd_reset) != 0);
}

void kb_node_bus_forward_pointer(uint8_t op, uint8_t code, bool pressed)
{
	/* (logical_id << 8) | local_index, the documented input_id shape: the
	 * pointer op is the logical id, its button/direction the index. An edge
	 * the bus refuses is not retried (edges carry no state to resync from);
	 * a departed or rejoining follower's held pointer is released by the
	 * coordinator's synthesized releases. */
	(void)kb_fwd_submit(REMAPPR_INPUT_POINTER,
			    (uint16_t)(((uint16_t)op << 8) | code), pressed, 0U);
	LOG_DBG("forward pointer op %u code %u %s upstream", op, code,
		pressed ? "down" : "up");
}

void kb_node_bus_reset_forward(void)
{
	atomic_set(&kb_fwd_reset, 1);
	remappr_app_loop_wake(); /* the run loop re-syncs the forward caches */
}

/* Role observer (§N5a), on the node_bus thread: a runtime role change
 * (degrade/rejoin) invalidates the follower forward edge-cache and the
 * coordinator merge buffer, so reset both (each is thread-safe) and the new
 * role starts from a clean report. Never fires for the role a node boots with. */
static void kb_role_reset_caches(uint8_t role)
{
	ARG_UNUSED(role);
	kb_node_bus_reset_forward();
	kb_coordinator_reset_remote();
}

REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(kb_role_caches, kb_role_reset_caches);

void kb_node_bus_forward(const struct remappr_kbd_state *state)
{
	kb_fwd_want = *state;
	kb_fwd_sync();
}

/* The follower's engine resolved a Consumer-page media key (e.g. Volume-Up).
 * It has no local host, so forward the full-state usage upstream as an
 * INPUT_CONSUMER event; the master routes it out the active host link. The
 * consumer callback fires once per edge (usage on press, 0 on release); the
 * value is resynced from kb_fwd_sync, so a refused release is retried. */
void kb_node_bus_forward_consumer(uint16_t usage)
{
	kb_fwd_consumer_want = usage;
	kb_fwd_sync();
}

/* Same as the consumer path for a GD System Control usage (power/sleep/wake).
 * The follower has no host link of its own, so without this a &syscontrol key on
 * a follower module does nothing at all. */
void kb_node_bus_forward_sysctrl(uint16_t usage)
{
	kb_fwd_sysctrl_want = usage;
	kb_fwd_sync();
}

/* While this node drives its own link, keep the forward value current: a later
 * demotion re-emits it upstream, and a release sent locally must not leave a stale
 * press behind. With the cluster uplink, the arbiter's uplink sink owns this value. */
void kb_node_bus_track_consumer(uint16_t usage)
{
	if (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER_UPLINK)) {
		kb_fwd_consumer_want = usage;
	}
}

void kb_node_bus_track_sysctrl(uint16_t usage)
{
	if (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER_UPLINK)) {
		kb_fwd_sysctrl_want = usage;
	}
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
