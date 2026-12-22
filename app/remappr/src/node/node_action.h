/*
 * Direct actions (TBL_ACTION_BINDING) of a mouse or joystick node: resolve one
 * against what the node can do and hand it to the node's route. An action with
 * no route is refused, so the input keeps its native function instead of going
 * dead (composable-node plan, phase 1).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_ACTION_H_
#define REMAPPR_NODE_ACTION_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/action.h>

/** Carry @p d out for the input at @p pos. @return false when this node cannot;
 *  the answer is the same for an action's press and its release. */
typedef bool (*node_route_fn)(uint16_t pos, const struct remappr_output_descriptor *d);

/** Run @p a, bound to the input at @p pos, through @p routes (indexed by action
 *  kind, @p count entries, NULL = no route). @return false when the node cannot
 *  do it: the input's keymap or native control then applies. */
static inline bool node_action_run(enum remappr_personality pers,
				   const struct remappr_action_caps *caps,
				   const node_route_fn *routes, size_t count,
				   const struct remappr_action *a, uint16_t pos, bool pressed)
{
	struct remappr_output_descriptor d;

	if (remappr_action_resolve(pers, caps, a, pressed, &d) != REMAPPR_ACTION_OK) {
		return false;
	}
	if (d.kind == REMAPPR_ACT_NONE) {
		return true; /* disabled on purpose */
	}
	return d.kind < count && routes[d.kind] != NULL && routes[d.kind](pos, &d);
}

#endif /* REMAPPR_NODE_ACTION_H_ */
