/*
 * Remappr keyboard_node — behavior action sinks + output fan-out.
 *
 * Split from main.c (see kb_internal.h). The engine is platform-pure: non-HID
 * behaviors report through callbacks, and this file maps those a keyboard has of
 * its own (unicode, autocorrect, mouse keys) onto real ops. kb_engine_sinks()
 * wires them to the engine; under CONFIG_REMAPPR_PERSONALITY_ADAPTER the resolver
 * routes the actions through adapter_route() instead. What every node does the
 * same way is ../engine/node_engine.c (keys, media keys, system control),
 * ../node_sinks.c (system, output, peripheral) and ../node_lighting.c.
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
#include <remappr/cluster_coord.h>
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

/* Over the sinks every node shares (engine/node_engine.c sinks_register): the
 * keyboard's own. The base layer's is no output, so it goes in with the adapter
 * too. */
void kb_engine_sinks(struct remappr_engine *e)
{
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* §F opt-in: routes the system, mouse, output, lighting and consumer sinks
	 * through the action resolver and its capability gate, in place of the
	 * shared ones, so exactly one path emits. System control has no action kind
	 * (they are frozen on the wire), so its shared sink stays. */
	remappr_personality_adapter_init(e, kb_adapter_personality, &kb_action_caps,
					 adapter_route, NULL);
#else
	remappr_engine_set_unicode_cb(e, engine_unicode_action, NULL);
	remappr_engine_set_autocorrect_cb(e, engine_autocorrect_action, NULL);
#if defined(CONFIG_REMAPPR_HID_MOUSE) || defined(CONFIG_REMAPPR_NODE_BUS)
	remappr_engine_set_mouse_cb(e, engine_mouse_action, NULL);
#endif
#endif
	/* Registered before the saved layer is restored (engine_setup()). */
	remappr_engine_set_base_persist_cb(e, kb_base_layer_persist, NULL);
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
		remappr_coord_consumer(usage);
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
