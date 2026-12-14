/*
 * Remappr behavior engine — conditional layers (§44.3 tri-layer) (split out of behavior.c for navigability;
 * see behavior_internal.h). Built with the conditionals family
 * (CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS). Pure C; all engine state lives in the caller-owned
 * struct remappr_engine. Functions crossing the core boundary use the eng_
 * prefix and are declared in behavior_internal.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

#include <string.h>

/* ---- conditional layers (§44.3 tri-layer) -------------------------------- */

/* Is `layer` currently active by any mechanism the resolver scans? */
static bool layer_is_active(struct remappr_engine *e, uint8_t layer)
{
	for (uint8_t i = 0; i < e->layer_depth; i++) {
		if (e->layer_stack[i] == layer) {
			return true;
		}
	}
	if (e->sticky_layer >= 0 && (uint8_t)e->sticky_layer == layer) {
		return true;
	}
	return e->base_layer == layer;
}

/* All of a conditional's if-layers active right now? */
static bool cond_holds(struct remappr_engine *e,
		       const struct remappr_conditional *c)
{
	for (uint8_t i = 0; i < c->num_if; i++) {
		if (!layer_is_active(e, c->if_layers[i])) {
			return false;
		}
	}
	return c->num_if > 0U;
}

/*
 * Reconcile auto-pushed conditional layers against the current active set.
 * Iterates to a fixed point so a then-layer that completes another condition
 * (chaining) settles in one call; bounded by the conditional count. Run before
 * resolve_cell so a press sees the right layer — the only consumer of the set.
 */
void eng_recompute_conditionals(struct remappr_engine *e)
{
	if (e->km == NULL || e->km->num_conditionals == 0U) {
		return;
	}
	/* cond_active is a u32 bitmask: conditionals past bit 31 are not
	 * trackable (and 1U << 32+ would be undefined), so they are ignored. */
	uint8_t n = (e->km->num_conditionals < 32U) ? e->km->num_conditionals
						    : 32U;

	for (uint8_t pass = 0; pass < n; pass++) {
		bool changed = false;

		for (uint8_t i = 0; i < n; i++) {
			const struct remappr_conditional *c =
				&e->km->conditionals[i];
			bool hold = cond_holds(e, c);
			bool active = (e->cond_active & (1U << i)) != 0U;

			if (hold && !active) {
				eng_layer_push(e, c->then_layer);
				e->cond_active |= (1U << i);
				changed = true;
			} else if (!hold && active) {
				eng_layer_pop(e, c->then_layer);
				e->cond_active &= ~(1U << i);
				changed = true;
			}
		}
		if (!changed) {
			break;
		}
	}
}

