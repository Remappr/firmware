// pattern-check: skip — moved from app/remappr/src/node/keyboard (kb_sinks.c, kb_node_bus.c, kb_pointer.c).
/*
 * The coordinator's state (subsys/remappr/cluster/include/remappr/cluster_coord.h,
 * docs/plans/universal-device-model.md §9.1): what each member holds, kept apart, so
 * one member's release never clears what another member or this node still holds.
 *
 * A member's resolved input arrives on the node-bus thread. Its keys and usages go
 * out the active host link from there, merged with the node's own under one lock;
 * they are not resolved again through this node's keymap. Its pointer belongs to
 * the run loop: edges cross through the image's queue, motion as a sum.
 *
 * Whatever a departed member still held, the node bus releases through the same
 * sink (nb_synthesize_releases()), so a slot that holds nothing is free again.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>

#include <remappr/app_loop.h>
#include <remappr/behavior_table.h> /* REMAPPR_MOUSE_HELD_BIT */
#include <remappr/cluster.h>
#include <remappr/cluster_coord.h>
#include <remappr/cluster_fwd.h>
#include <remappr/hid_report.h>
#include <remappr/host_link.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/node_roster.h>

#include "cluster_gamepad.h"
#include "cluster_place.h"

LOG_MODULE_DECLARE(remappr_cluster, LOG_LEVEL_INF);

/* A slot's member is its short-id, for nothing is kept once it left. No member has 0. */
#define SLOT_FREE 0U

/* The slot of member @p src in a table of @p n, else a free one that is now its own;
 * the caller frees it once it holds nothing. @return -1 when there is neither. */
static int source_slot(uint8_t *slots, size_t n, uint8_t src)
{
	int free_slot = -1;

	for (int i = (int)n - 1; i >= 0; i--) {
		if (slots[i] == src) {
			return i;
		}
		if (slots[i] == SLOT_FREE) {
			free_slot = i;
		}
	}
	if (free_slot >= 0) {
		slots[free_slot] = src;
	}
	return free_slot;
}

/* ---- keys ------------------------------------------------------------------ */

/* A source past the table shares the last slot.
 * shortcut: the roster allows 16 nodes, so with 9+ holding keys at once two can still
 * clear each other's, raise this if a cluster ever has more than 8 followers. */
#define KEY_SOURCES 8U

static struct {
	uint8_t slots[KEY_SOURCES];
	struct remappr_kbd_state held[KEY_SOURCES];
} keys;
static const struct remappr_kbd_state no_keys;
BUILD_ASSERT(sizeof(no_keys) >= sizeof(keys.slots), "no_keys also stands for no slot taken");
/* This node's last report, so that a member's change can drive the link again. */
static struct remappr_kbd_state own_keys;
/* Guards the keys and usages: the run loop reports, the node-bus thread merges.
 * Recursive: a member's key reports through remappr_coord_kbd(). */
static K_MUTEX_DEFINE(report_lock);

void remappr_coord_kbd(const struct remappr_kbd_state *own)
{
	struct remappr_kbd_state merged = *own;

	k_mutex_lock(&report_lock, K_FOREVER);
	own_keys = *own;
	if (remappr_coord_forwards()) {
		remappr_cluster_fwd_kbd(own); /* no local host */
	} else {
		/* A follower's own keys alone (§5.4), also while the bus releases those of
		 * its former members one by one: the arbiter picks the cluster uplink while
		 * it is ready, else this node's own link. */
		const size_t sources = remappr_node_bus_is_main() ? KEY_SOURCES : 0U;

		for (size_t s = 0U; s < sources; s++) {
			const uint8_t *const held = (const uint8_t *)&keys.held[s];

			/* A state is all bit sets: the modifiers, then the keys. */
			for (size_t i = 0U; i < sizeof(merged); i++) {
				((uint8_t *)&merged)[i] |= held[i];
			}
		}
		(void)remappr_host_link_submit(&merged);
	}
	k_mutex_unlock(&report_lock);
}

static void member_key(uint8_t src, uint8_t usage, bool pressed)
{
	k_mutex_lock(&report_lock, K_FOREVER);

	int slot = source_slot(keys.slots, KEY_SOURCES, src);

	if (slot < 0) {
		slot = KEY_SOURCES - 1U; /* full: share the last slot */
		keys.slots[slot] = src;
	}
	/* A forwarded 0xE0..0xE7 usage is a modifier — fold it into the modifier
	 * byte; every other usage is an ordinary key. */
	if (!remappr_kbd_set_modifier_key(&keys.held[slot], usage, pressed)) {
		remappr_kbd_set_key(&keys.held[slot], usage, pressed);
	}
	if (memcmp(&keys.held[slot], &no_keys, sizeof(no_keys)) == 0) {
		keys.slots[slot] = SLOT_FREE;
	}
	remappr_coord_kbd(&own_keys);
	k_mutex_unlock(&report_lock);
}

/* ---- Consumer and System Control usages ------------------------------------ */

/* Their reports carry one usage, and each source sends the one it holds (0 on
 * release). The last press owns the channel: only its owner's 0 clears the host, and
 * a new press from anyone replaces a usage whose release was lost. An older hold is
 * not re-sent, because that would fire a one-shot twice. */
enum channel {
	CONSUMER,
	SYSCTRL,
	CHANNELS,
};

#define OWNER_SELF 0x100U /* above every 8-bit short-id */

static struct {
	uint16_t owner;
	uint16_t usage; /* 0 = none */
} channels[CHANNELS];

/* The arbiter owns the transport and the release-on-link-switch. */
static void channel_send(enum channel ch, uint16_t usage)
{
	if (ch == CONSUMER) {
		remappr_host_link_consumer(usage);
		return;
	}
	remappr_host_link_sysctrl(usage);
}

static void channel_hold(enum channel ch, uint16_t owner, uint16_t usage)
{
	k_mutex_lock(&report_lock, K_FOREVER);
	if (usage != 0U || (channels[ch].usage != 0U && channels[ch].owner == owner)) {
		channels[ch].owner = owner;
		channels[ch].usage = usage;
		channel_send(ch, usage);
	}
	k_mutex_unlock(&report_lock);
}

void remappr_coord_consumer(uint16_t usage)
{
	if (remappr_coord_forwards()) {
		remappr_cluster_fwd_consumer(usage);
		return;
	}
	remappr_cluster_fwd_track_consumer(usage);
	channel_hold(CONSUMER, OWNER_SELF, usage);
}

void remappr_coord_sysctrl(uint16_t usage)
{
	if (remappr_coord_forwards()) {
		remappr_cluster_fwd_sysctrl(usage);
		return;
	}
	remappr_cluster_fwd_track_sysctrl(usage);
	channel_hold(SYSCTRL, OWNER_SELF, usage);
}

/* ---- pointers -------------------------------------------------------------- */

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
/* A pointer edge in the image's queue: source << 24 | op << 16 | code << 8 | pressed. */
static int32_t edge_pack(const struct remappr_input_event *ev)
{
	/* input_id is op << 8 | code */
	return (int32_t)(((uint32_t)ev->src << 24) | ((uint32_t)ev->input_id << 8) |
			 (ev->pressed ? 1U : 0U));
}

/* Buttons and directions held per source (§9.2), as remappr_coord_held() has them.
 * Run loop only. */
static struct {
	uint8_t slots[REMAPPR_ROSTER_MAX];
	uint16_t held[REMAPPR_ROSTER_MAX];
} pointers;

/* What members moved since the run loop last looked: written on the node-bus thread,
 * one record per member report, so it is summed here and the loop takes the sum. One
 * queue entry per record would, at a sensor's pace, fill the queue and drop a key
 * release (a stuck key). */
struct motion {
	int32_t dx;
	int32_t dy;
	int32_t wheel;
	int32_t hwheel;
};

static struct k_spinlock motion_lock;
static struct motion motion;
/* Set by a role change on the node-bus thread, consumed on the run loop (the pointer
 * slots' one owner), like remappr_cluster_fwd_reset. */
static atomic_t release_pointers;

static void held_report(void)
{
	uint16_t all = 0U;

	for (size_t i = 0U; i < ARRAY_SIZE(pointers.held); i++) {
		all |= pointers.held[i];
	}
	remappr_coord_held(all);
}

/* The member already scaled and accelerated it (ruling 3): handed on unshaped. */
static void motion_drain(void)
{
	k_spinlock_key_t key = k_spin_lock(&motion_lock);
	const struct motion got = motion;

	motion = (struct motion){0};
	k_spin_unlock(&motion_lock, key);
	remappr_coord_motion(got.dx, got.dy, got.wheel, got.hwheel);
}

static void member_holds(uint8_t src, uint8_t bit, bool pressed)
{
	const int slot = source_slot(pointers.slots, ARRAY_SIZE(pointers.slots), src);

	if (slot < 0) {
		if (pressed) {
			LOG_WRN("pointer: no slot for node %u", src);
		}
		return;
	}
	if (pressed || pointers.held[slot] != 0U) {
		/* Motion that arrived before this edge goes out before it (D5 HIL): the
		 * tick would take it only after the button, ending a drag early. */
		motion_drain();
		WRITE_BIT(pointers.held[slot], bit, pressed);
		held_report();
	}
	if (pointers.held[slot] == 0U) {
		pointers.slots[slot] = SLOT_FREE;
	}
}

static void member_motion(const struct remappr_input_event *ev)
{
	int8_t hi;
	int8_t lo;

	if (remappr_input_pair_unpack(ev, &hi, &lo) != REMAPPR_NP_OK) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&motion_lock);

	if (ev->kind == REMAPPR_INPUT_MOTION) {
		motion.dx += hi;
		motion.dy += lo;
	} else {
		motion.wheel += hi;
		motion.hwheel += lo;
	}
	k_spin_unlock(&motion_lock, key);
	remappr_app_loop_wake(); /* the run loop reports it on its next pass */
}

void remappr_coord_tick(void)
{
	if (atomic_cas(&release_pointers, 1, 0)) {
		memset(&pointers, 0, sizeof(pointers));
		held_report();
	}
	motion_drain();
}

void remappr_coord_run(int32_t edge)
{
	const uint8_t op = (uint8_t)((uint32_t)edge >> 16);
	const uint8_t code = (uint8_t)((uint32_t)edge >> 8);
	const bool pressed = ((uint32_t)edge & 1U) != 0U;

	if (REMAPPR_MOUSE_HOLDS(op, code)) {
		member_holds((uint8_t)((uint32_t)edge >> 24), REMAPPR_MOUSE_HELD_BIT(op, code),
			     pressed);
	}
}
#endif /* CONFIG_REMAPPR_CLUSTER_MOTION */

/* ---- the node bus's input, on its thread ------------------------------------ */

static void on_input(const struct remappr_input_event *ev, void *user)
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
		if (remappr_coord_raw_input(ev)) {
			break;
		}
#endif
		member_key(ev->src, (uint8_t)ev->input_id, ev->pressed);
		break;
	case REMAPPR_INPUT_CONSUMER:
		/* Full-state: input_id carries the usage, 0 on release. */
		channel_hold(CONSUMER, ev->src, ev->input_id);
		break;
	case REMAPPR_INPUT_SYSCTRL:
		channel_hold(SYSCTRL, ev->src, ev->input_id);
		break;
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	case REMAPPR_INPUT_ENCODER:
	case REMAPPR_INPUT_SLIDER:
		/* A mode-B member applies its own, so a raw one is not for us. */
		(void)remappr_coord_raw_input(ev);
		break;
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
	case REMAPPR_INPUT_POINTER:
		remappr_coord_post(edge_pack(ev));
		break;
	case REMAPPR_INPUT_MOTION:
	case REMAPPR_INPUT_SCROLL:
		member_motion(ev);
		break;
#endif
	default:
		break; /* AXIS (D5 defers the joystick), unknown kinds, no pointer here */
	}
#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* its idle poll finds a retry */
	if (remappr_host_link_replay_pending()) {
		remappr_app_loop_wake(); /* asleep with no deadline, it would not retry */
	}
#endif
}

/* Role observer (§N5a), on the node-bus thread: the new role starts from a clean
 * report, and the forwarder sends what is held as fresh presses. A node that now
 * forwards upstream drops its own held usages from this link too: their release will
 * go upstream and never reach this table. Never fires for the role a node boots with. */
static void on_role(uint8_t role)
{
	ARG_UNUSED(role);
	remappr_cluster_fwd_reset();

	/* What stays down on the host: nothing of a node that forwards from now on. */
	const struct remappr_kbd_state *const left =
		remappr_coord_forwards() ? &no_keys : &own_keys;

	k_mutex_lock(&report_lock, K_FOREVER);
	if (memcmp(keys.slots, &no_keys, sizeof(keys.slots)) != 0 ||
	    memcmp(left, &own_keys, sizeof(own_keys)) != 0) {
		/* A key goes up: the host hears it now, not with this node's next one. */
		(void)remappr_host_link_submit(left);
	}
	memset(&keys, 0, sizeof(keys));
	for (size_t ch = 0U; ch < CHANNELS; ch++) {
		if (channels[ch].usage == 0U ||
		    (channels[ch].owner == OWNER_SELF && !remappr_coord_forwards())) {
			continue;
		}
		channels[ch].usage = 0U;
		channel_send(ch, 0U);
	}
	k_mutex_unlock(&report_lock);

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
	K_SPINLOCK(&motion_lock) {
		motion = (struct motion){0}; /* for a role this node left */
	}
	atomic_set(&release_pointers, 1);
	remappr_app_loop_wake();
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
	remappr_coord_gamepad_role();
#endif
}

/* Observers run in name order: this one before those that wake the run loop to tell
 * the host of the new role. */
REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(cluster_coord, on_role);

void remappr_coord_start(void)
{
	remappr_node_bus_set_input_sink(on_input, NULL);
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	remappr_coord_place_start();
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
	remappr_coord_gamepad_start();
#endif
}
