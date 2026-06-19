/*
 * Remappr personality output adapter (§F, Phase F) — OPT-IN glue.
 *
 * Sits between the behavior engine's discrete action callbacks (system / mouse /
 * output / lighting) and a board's transports. On each engine callback it builds
 * the matching semantic struct remappr_action, runs it through the pure resolver
 * remappr_action_resolve() against the boot-resolved personality (so a MOUSE_NODE
 * cannot emit a keyboard/lighting action, etc.), and on success hands the
 * concrete output descriptor to the app-supplied route sink — which performs the
 * actual emission with the app's existing transport code. The adapter is policy
 * (translate + resolve + personality-gate); the route sink is mechanism (drive
 * the transports). This split keeps transport wiring in the app, not duplicated
 * here, and the adapter has zero Zephyr dependency so it is native_sim-tested.
 *
 * The keyboard/consumer BITMAP path is unchanged: the engine still produces the
 * settled remappr_kbd_state through its report callback, and the app still fans
 * that to USB/BLE/radio. This adapter only intercepts the discrete per-action
 * callbacks, which already fire one-action-per-edge.
 *
 * It REPLACES the engine's discrete callback registration, so a board enables
 * EITHER this adapter OR its own hand-rolled engine_*_action sinks, never both
 * (gate on CONFIG_REMAPPR_PERSONALITY_ADAPTER). The existing direct keymap path
 * stays the default until the adapter proves parity.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_PERSONALITY_ADAPTER_H_
#define REMAPPR_PERSONALITY_ADAPTER_H_

#include <remappr/action.h> /* struct remappr_output_descriptor, enum remappr_personality */

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_engine; /* fully defined via <remappr/behavior.h> in the .c */

/**
 * App-supplied routing sink: emit a RESOLVED output descriptor on the live
 * transports. Called only for actions the personality may emit (the adapter has
 * already validated and personality-gated @p desc). The app typically switches
 * on @p desc->kind and delegates to its existing per-kind transport handlers.
 */
typedef void (*remappr_personality_route_cb)(
	void *user, const struct remappr_output_descriptor *desc);

/**
 * Initialize the adapter and register it as @p engine's system/mouse/output/
 * lighting callbacks (replacing any previously registered discrete sinks).
 *
 * @param engine      the behavior engine to bind to (already engine_init'd).
 * @param personality the boot-resolved identity the resolver gates against.
 * @param route       sink invoked with each resolved descriptor (NULL = drop).
 * @param user        opaque pointer passed back to @p route.
 */
void remappr_personality_adapter_init(struct remappr_engine *engine,
				      enum remappr_personality personality,
				      remappr_personality_route_cb route,
				      void *user);

/** The personality the adapter is currently gating against. */
enum remappr_personality remappr_personality_adapter_active(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PERSONALITY_ADAPTER_H_ */
