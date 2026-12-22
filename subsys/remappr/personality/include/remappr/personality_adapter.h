/*
 * Remappr personality output adapter (§F, Phase F) — OPT-IN glue.
 *
 * Sits between the behavior engine's discrete action callbacks (system / mouse /
 * output / lighting) and a board's transports. On each engine callback it builds
 * the matching semantic struct remappr_action, runs it through the pure resolver
 * remappr_action_resolve() against what this node can carry out (so an image
 * without the function or service an action needs drops it), and on success hands the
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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
 * transports. Called only for actions the node may emit (the adapter has
 * already validated and capability-gated @p desc). The app typically switches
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
 * @param caps        what this node has a route for; must outlive the adapter.
 * @param route       sink invoked with each resolved descriptor (NULL = drop).
 * @param user        opaque pointer passed back to @p route.
 */
void remappr_personality_adapter_init(struct remappr_engine *engine,
				      enum remappr_personality personality,
				      const struct remappr_action_caps *caps,
				      remappr_personality_route_cb route,
				      void *user);

/** The personality the adapter is currently gating against. */
enum remappr_personality remappr_personality_adapter_active(void);

struct remappr_action_binding; /* fully defined via <remappr/config_blob.h> in the .c */

// pattern-check: skip borrowed-table holder + linear position lookup reusing emit(), no abstraction
/**
 * Load the decoded §F action-binding table (TBL_ACTION_BINDING) the adapter
 * consumes on key events. @p bindings is BORROWED — it must outlive the adapter
 * (typically the decoded-keymap storage the app keeps for the active config).
 * Replaces any previous table; pass @p bindings = NULL / @p count = 0 to clear.
 * The table is a flat physical-position → semantic-action map.
 */
void remappr_personality_adapter_set_action_bindings(
	const struct remappr_action_binding *bindings, size_t count);

/**
 * Feed a raw key event (physical @p position, @p pressed edge) to the §F action
 * bindings: if a binding is present for @p position, resolve it for this node
 * and route the output (the personality-OUTPUT path). The input glue
 * calls this per key event; whether it ALSO runs the position through the
 * behavior engine (additive) or suppresses it (replace) is the glue's policy —
 * the adapter only reports whether a binding ran. @return true if a binding
 * handled @p position, false if none matched or this node cannot do its action
 * (the position then keeps its own function).
 */
bool remappr_personality_adapter_key(uint16_t position, bool pressed);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PERSONALITY_ADAPTER_H_ */
