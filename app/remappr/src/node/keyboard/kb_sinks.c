/*
 * Remappr keyboard_node — behavior action sinks + output fan-out.
 *
 * Split from main.c (see kb_internal.h). The engine is platform-pure: non-HID
 * behaviors (system / output / lighting-effect / unicode / consumer / sysctrl /
 * ...) report through callbacks and this file maps each onto a real op, and the
 * settled keyboard state fans out to every compiled transport (USB HID / BLE
 * HOGP / 2.4 GHz radio) in engine_report(). kb_engine_sinks() wires them to
 * the engine; under CONFIG_REMAPPR_PERSONALITY_ADAPTER the resolver routes the
 * same handlers through adapter_route() instead. What every node does the same
 * way (system, output, lighting, peripheral) is ../node_sinks.c and
 * ../node_lighting.c.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>
#include <remappr/host_link.h>
#if defined(CONFIG_REMAPPR_NODE_BUS)
/* remappr_node_bus_is_main — the runtime role, read by every sink that has to
 * pick "drive my own host link" vs "forward upstream" (sysctrl, consumer, the
 * settled report). Included here rather than beside the coordinator-merge block
 * below because the sinks above it need it too. */
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/function.h>
#include <remappr/personality_adapter.h>
#endif

#include "engine/node_engine.h"
#include "node_sinks.h" /* system, output, lighting, peripheral */
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
#include "mouse/mouse_config.h"
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* ---- §44.3 behavior action sinks ----------------------------------------
 *
 * The engine is platform-pure: non-HID behaviors (system / output / lighting)
 * report through callbacks and the app maps them onto real ops. Each sink is
 * compiled only where its transport exists; until registered the behavior is a
 * no-op (engine contract). Pointer actions do NOT come through here: they are a
 * §F action kind handled by kb_pointer.c, which owns the hold-repeat state and
 * submits through the host-link arbiter (every board now carries the composite
 * mouse interface, CONFIG_REMAPPR_HID_MOUSE).
 */

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Personality the output adapter resolves actions for. The boot path sets it
 * from the resolved role before engine_setup() so recovery labels the adapter
 * RECOVERY (not the app default) and the safe blob's verbs route correctly
 * through remappr_personality_can_emit(). */
enum remappr_personality kb_adapter_personality =
	REMAPPR_PERSONALITY_KEYBOARD_NODE;

/* What adapter_route() has a sink for. Not REMAPPR_FN_KBD: keys go out in the
 * engine's report only. A follower forwards pointer edges to its coordinator,
 * so it needs no pointer interface of its own. */
static const struct remappr_action_caps kb_action_caps = {
	.functions = (REMAPPR_FUNCTION_BITS & ~REMAPPR_FN_KBD) |
		     (IS_ENABLED(CONFIG_REMAPPR_NODE_BUS) ? REMAPPR_FN_POINTER : 0U),
	.services = NODE_ACTION_SERVICES |
		    (IS_ENABLED(CONFIG_REMAPPR_NODE_MOUSE) ? BIT(REMAPPR_ACT_DEVICE) : 0U),
	.verbs = BIT_MASK(REMAPPR_SYS_ACTION_LAST + 1), /* a key is never native: all */
};
#else
/* REMAPPR_BH_UNICODE observer. The engine itself types the codepoint with the
 * host input-method sequence selected over GET/SET_UNICODE_MODE (§5.2-E); this
 * callback only observes it. */
static void engine_unicode_action(void *user, uint32_t codepoint)
{
	ARG_UNUSED(user);
	LOG_DBG("Unicode behavior: U+%04X", (unsigned int)codepoint);
}

/* REMAPPR_BH_AUTOCORRECT observer: the engine's on-device corrector was toggled
 * (the matcher runs inside the engine against the bound TBL_AUTOCORRECT). */
static void engine_autocorrect_action(void *user, bool enabled)
{
	ARG_UNUSED(user);
	LOG_INF("Autocorrect behavior: %s", enabled ? "on" : "off");
}

/* REMAPPR_BH_CONSUMER: the Consumer-page usage (0 on release) goes out the one
 * active host link, as the personality adapter routes it. Calling the USB
 * interface directly meant a media key never reached the dongle or BLE, never
 * left a follower, and could fire on a host the node is not typing to. */
static void engine_consumer_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		remappr_cluster_fwd_consumer(usage); /* follower: no local host */
		return;
	}
	kb_coordinator_apply_local_consumer(usage); /* merged with the followers' */
#else
	remappr_host_link_consumer(usage);
#endif
}

#if defined(CONFIG_REMAPPR_HID_MOUSE) || defined(CONFIG_REMAPPR_NODE_BUS)
/* REMAPPR_BH_MOUSE: a mouse button / move / scroll bound to a key, applied as
 * the personality adapter applies REMAPPR_ACT_POINTER. Without this sink the
 * engine dropped every mouse-key behavior. A follower forwards the edge upstream
 * even without a mouse interface of its own, as the adapter's path does. */
static void engine_mouse_action(void *user, enum remappr_mouse_op op, uint8_t code,
				bool pressed)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (kb_pointer_forwards()) {
		remappr_cluster_fwd_pointer((uint8_t)op, code, pressed);
		return;
	}
#endif
	kb_pointer_action((uint8_t)op, code, pressed, 0U);
}
#endif

#endif /* !CONFIG_REMAPPR_PERSONALITY_ADAPTER */

/* REMAPPR_BH_SYS_CTRL: route the GD System Control usage (0 on release) out the
 * one active host link, exactly as a media key is routed — the arbiter picks the
 * transport and releases a held usage when the link changes, so a power key
 * cannot fire on a host the node is no longer typing to. A transport with no
 * system-control leg leaves the sink NULL and the key is a no-op there.
 *
 * Registered on BOTH sink paths (kb_engine_sinks): the §F action
 * model has no system-control action kind — the kinds are wire-frozen and
 * appending one is a spec change — so this stays a direct engine callback rather
 * than going through the personality adapter's resolver. */
static void engine_sysctrl_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		/* Follower: no local host — forward upstream, exactly as a media key
		 * is forwarded, so the coordinator routes it out the active link. */
		remappr_cluster_fwd_sysctrl(usage);
		return;
	}
	kb_coordinator_apply_local_sysctrl(usage); /* merged with the followers' */
#else
	remappr_host_link_sysctrl(usage);
#endif
}

/* Over the sinks every node shares (engine/node_engine.c sinks_register): what a
 * keyboard also merges with its followers or forwards upstream. The base layer's
 * is no output, so it goes in with the adapter too. */
void kb_engine_sinks(struct remappr_engine *e)
{
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* §F opt-in: routes the system, mouse, output, lighting and consumer sinks
	 * through the action resolver and its capability gate, in place of the
	 * shared ones, so exactly one path emits. */
	remappr_personality_adapter_init(e, kb_adapter_personality, &kb_action_caps,
					 adapter_route, NULL);
#else
	remappr_engine_set_unicode_cb(e, engine_unicode_action, NULL);
	remappr_engine_set_autocorrect_cb(e, engine_autocorrect_action, NULL);
	remappr_engine_set_consumer_cb(e, engine_consumer_action, NULL);
#if defined(CONFIG_REMAPPR_HID_MOUSE) || defined(CONFIG_REMAPPR_NODE_BUS)
	remappr_engine_set_mouse_cb(e, engine_mouse_action, NULL);
#endif
#endif
	remappr_engine_set_sysctrl_cb(e, engine_sysctrl_action, NULL);
	/* Registered before the saved layer is restored (engine_setup()). */
	remappr_engine_set_base_persist_cb(e, kb_base_layer_persist, NULL);
}

/*
 * Host-link arbitration now lives in the reusable arbiter subsystem
 * (subsys/remappr/host_link): it picks the single highest-priority ready
 * transport (USB > 2.4 GHz dongle > BLE), releases every key on the link it
 * leaves so a switch cannot strand a held key, and fans the settled report out
 * through the remappr_hid_sink vtable. A node plugged into a host by USB while
 * still paired to a dongle would otherwise type twice on that host (once per
 * path). This app just hands the arbiter the settled state (engine_report) and
 * routes forwarded media keys (remappr_host_link_consumer); the built-in
 * USB/BLE/radio sinks are registered once at init (kb_engine.c).
 */

#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/hid_report.h> /* remappr_kbd_set_key on the remote union */

/* The coordinator-merge machinery compiles in every node-bus build; whether it is
 * exercised is a runtime decision (remappr_node_bus_is_main), so one binary can
 * boot as coordinator or follower. Follower-forwarded keys accumulate here and are
 * OR-merged into every report,
 * so an aggregated node's keys ride whatever host link is active (USB, else the
 * 2.4 GHz dongle, else BLE) — NOT a hardwired USB submit. kb_local_state caches
 * this node's own last report so a remote-only change can re-drive the active
 * link. The recursive mutex serializes engine_report (engine thread) against
 * kb_coordinator_apply_remote (node_bus RX thread). */
/* Each follower's forwarded keys, kept apart and OR-merged into the report: with
 * one shared state, two followers holding the same usage lost it when either
 * released. A slot is free while it holds nothing, so a member that left (node_bus
 * released its keys) gives its slot back. A source past the table shares the last
 * slot (the old behavior).
 * shortcut: the roster allows 16 nodes, so with 9+ holding keys at once two can still
 * clear each other's, raise this if a cluster ever has more than 8 followers. */
#define KB_REMOTE_SOURCES 8U

/* Consumer and System Control reports carry one usage, and each source sends the
 * one it holds (0 on release). The last press owns the channel: only its owner's
 * 0 clears the host, and a new press from anyone replaces a usage whose release
 * was lost. An older hold is not re-sent, because that would fire a one-shot twice. */
enum kb_held_kind {
	KB_HELD_CONSUMER,
	KB_HELD_SYSCTRL,
	KB_HELD_KINDS,
};

#define KB_HELD_OWNER_LOCAL 0x100U /* above every 8-bit short-ID */

static struct {
	uint16_t owner;
	uint16_t usage; /* 0 = none */
} kb_held[KB_HELD_KINDS];

static struct {
	uint8_t src;  /* short-ID; meaningful while st holds something */
	struct remappr_kbd_state st;
} kb_remote[KB_REMOTE_SOURCES];
static struct remappr_kbd_state kb_local_state;
K_MUTEX_DEFINE(kb_report_lock);

static bool kb_remote_holds(size_t s)
{
	static const struct remappr_kbd_state none;

	return memcmp(&kb_remote[s].st, &none, sizeof(none)) != 0;
}

static void kb_sinks_remote_merge(struct remappr_kbd_state *dst)
{
	for (size_t s = 0; s < KB_REMOTE_SOURCES; s++) {
		dst->modifiers |= kb_remote[s].st.modifiers;
		for (size_t i = 0; i < sizeof(dst->bitmap); i++) {
			dst->bitmap[i] |= kb_remote[s].st.bitmap[i];
		}
	}
}

static struct remappr_kbd_state *kb_remote_slot(uint8_t src)
{
	size_t free_slot = KB_REMOTE_SOURCES;

	for (size_t s = 0; s < KB_REMOTE_SOURCES; s++) {
		if (!kb_remote_holds(s)) {
			if (free_slot == KB_REMOTE_SOURCES) {
				free_slot = s;
			}
		} else if (kb_remote[s].src == src) {
			return &kb_remote[s].st;
		}
	}
	if (free_slot == KB_REMOTE_SOURCES) {
		free_slot = KB_REMOTE_SOURCES - 1U; /* full: share the last slot */
	}
	kb_remote[free_slot].src = src;
	return &kb_remote[free_slot].st;
}

void kb_coordinator_apply_remote(uint8_t src, uint8_t usage, bool pressed)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);

	struct remappr_kbd_state *st = kb_remote_slot(src);

	/* A forwarded 0xE0..0xE7 usage is a modifier — fold it into the modifier
	 * byte; every other usage is an ordinary key. */
	if (!remappr_kbd_set_modifier_key(st, usage, pressed)) {
		remappr_kbd_set_key(st, usage, pressed);
	}
	engine_report(NULL, &kb_local_state);
	k_mutex_unlock(&kb_report_lock);
}

/* The arbiter owns the transport and the release-on-link-switch. */
static void kb_held_send(enum kb_held_kind kind, uint16_t usage)
{
	if (kind == KB_HELD_CONSUMER) {
		remappr_host_link_consumer(usage);
		return;
	}
	remappr_host_link_sysctrl(usage);
}

static void kb_held_apply(enum kb_held_kind kind, uint16_t owner, uint16_t usage)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);
	if (usage != 0U || (kb_held[kind].usage != 0U && kb_held[kind].owner == owner)) {
		kb_held[kind].owner = owner;
		kb_held[kind].usage = usage;
		kb_held_send(kind, usage);
	}
	k_mutex_unlock(&kb_report_lock);
}

void kb_coordinator_apply_remote_consumer(uint8_t src, uint16_t usage)
{
	kb_held_apply(KB_HELD_CONSUMER, src, usage);
}

void kb_coordinator_apply_remote_sysctrl(uint8_t src, uint16_t usage)
{
	kb_held_apply(KB_HELD_SYSCTRL, src, usage);
}

void kb_coordinator_apply_local_consumer(uint16_t usage)
{
	remappr_cluster_fwd_track_consumer(usage);
	kb_held_apply(KB_HELD_CONSUMER, KB_HELD_OWNER_LOCAL, usage);
}

void kb_coordinator_apply_local_sysctrl(uint16_t usage)
{
	remappr_cluster_fwd_track_sysctrl(usage);
	kb_held_apply(KB_HELD_SYSCTRL, KB_HELD_OWNER_LOCAL, usage);
}

/* §N5a: clear the accumulated follower keys on a runtime role change. On a
 * demote→follower this node stops merging; on a degrade→standalone it starts
 * from a clean local report (no stale remote keys leak into its own output).
 * A node that now forwards upstream drops its own held usages from this link
 * too: their release will go upstream and never reach this table. */
void kb_coordinator_reset_remote(void)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);
	memset(kb_remote, 0, sizeof(kb_remote));
	for (size_t kind = 0; kind < KB_HELD_KINDS; kind++) {
		if (kb_held[kind].usage == 0U ||
		    (kb_held[kind].owner == KB_HELD_OWNER_LOCAL && !KB_FOLLOWER_FORWARDS())) {
			continue;
		}
		kb_held[kind].usage = 0U;
		kb_held_send(kind, 0U);
	}
	k_mutex_unlock(&kb_report_lock);
}
#endif /* CONFIG_REMAPPR_NODE_BUS */

/* Engine output sink: hand the settled keyboard state to the host-link arbiter,
 * which drives it onto the single active transport (USB > 2.4 GHz > BLE). With
 * no host anywhere the arbiter drops the report — there is nobody to type to. */
void engine_report(void *user, const struct remappr_kbd_state *state)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		/* Follower: no local host — forward the resolved report UPSTREAM to the
		 * coordinator over node_bus instead of driving a local link. */
		remappr_cluster_fwd_kbd(state);
		return;
	}
	if (!remappr_node_bus_is_main()) {
		/* §5.4 follower: the arbiter picks the cluster uplink while it is
		 * ready, else this node's own link (alone). */
		(void)remappr_host_link_submit(state);
		return;
	}
	/* Coordinator: aggregate this node's local report with every follower's
	 * forwarded keys and hand the union to the arbiter, so a wired follower's
	 * keys fall back to radio/BLE with ours when USB goes away. The recursive
	 * report lock serializes this against kb_coordinator_apply_remote (RX thread). */
	struct remappr_kbd_state merged = *state;

	k_mutex_lock(&kb_report_lock, K_FOREVER);
	kb_local_state = *state;
	kb_sinks_remote_merge(&merged);
	(void)remappr_host_link_submit(&merged);
	k_mutex_unlock(&kb_report_lock);
#else
	/* Standalone: drive the settled report straight onto the active link. */
	(void)remappr_host_link_submit(state);
#endif /* runtime coordinator merge / follower forward vs standalone */
}

void kb_report_retry(void)
{
	if (!remappr_host_link_replay_due()) {
		return;
	}
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		return; /* a follower has no host link; a re-promotion replays */
	}
#endif
	kb_report_redrive();
}

void kb_report_redrive(void)
{
	/* The engine never re-sends a state it already handed over, so re-drive
	 * its current one (engine_report merges live follower keys on a
	 * coordinator) rather than a copy that may have gone stale since. */
	engine_report(NULL, &node_engine_get()->sent);
}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Route sink for the §F personality adapter: a RESOLVED descriptor demuxed back
 * to the same per-kind transport handlers used by the direct path — no transport
 * code is duplicated. The adapter has already personality-gated and validated the
 * action, so this only dispatches — including POINTER, which now lands on the
 * board's composite mouse interface (§F OQ2 closed). */
void adapter_route(void *user,
			  const struct remappr_output_descriptor *desc)
{
	ARG_UNUSED(user);

	/* The §F action-binding path (adapter_key) delivers BOTH the press and the
	 * release edge; the engine discrete-callback path only ever presses. So the
	 * edge (desc->pressed) must be honored here: a CONSUMER media key holds, and
	 * the trigger verbs (system/output/lighting) fire once on press. Without this
	 * a §F consumer key never releases (host auto-repeats) and the trigger verbs
	 * double-fire on release. */
	switch (desc->kind) {
	case REMAPPR_ACT_CONSUMER: {
		/* Media key: 16-bit usage on press, 0 (release) on the release edge. */
		uint16_t usage = desc->pressed ? desc->u.consumer.usage : 0U;
#if defined(CONFIG_REMAPPR_NODE_BUS)
		if (KB_FOLLOWER_FORWARDS()) {
			/* Follower: no local host — forward upstream to the coordinator. */
			remappr_cluster_fwd_consumer(usage);
		} else {
			/* Coordinator: merged with the followers' held usages. */
			kb_coordinator_apply_local_consumer(usage);
		}
#else
		/* Standalone: out the one active host link (USB/2.4G/BLE). */
		remappr_host_link_consumer(usage);
#endif
		break;
	}
	case REMAPPR_ACT_POINTER:
		/* Mouse button / move / scroll bound to a key. On a follower the edge
		 * goes upstream (a pointer action is identical under mode A and B, so
		 * it needs no position semantics); a coordinator or standalone node
		 * applies it to its own pointer state. */
#if defined(CONFIG_REMAPPR_NODE_BUS)
		if (kb_pointer_forwards()) {
			remappr_cluster_fwd_pointer(desc->u.pointer.op,
						    desc->u.pointer.code,
						    desc->pressed);
			break;
		}
#endif
		kb_pointer_action(desc->u.pointer.op, desc->u.pointer.code,
				  desc->pressed, desc->u.pointer.magnitude);
		break;
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	case REMAPPR_ACT_DEVICE: /* the pointer's DPI stages, sniper */
		mouse_config_device_action(desc->u.device.action, desc->u.device.value,
					   desc->pressed);
		break;
#endif
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
	case REMAPPR_ACT_GAMEPAD_BUTTON:
	case REMAPPR_ACT_GAMEPAD_HAT:
	case REMAPPR_ACT_GAMEPAD_AXIS:
		joystick_action(desc);
		break;
#endif
	default: /* system, output, lighting: on press */
		(void)node_local_route(0U, desc);
		break;
	}
}
#endif /* CONFIG_REMAPPR_PERSONALITY_ADAPTER */

#endif /* CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
