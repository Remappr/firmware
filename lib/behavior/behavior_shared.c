/*
 * Remappr behavior engine — helpers every behavior family calls (see
 * behavior_internal.h). Always built: the families that call them may each be
 * built out (lib/behavior/Kconfig), and a family's TU is then not linked. Pure
 * C; all engine state lives in the caller-owned struct remappr_engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip three existing engine helpers moved out of family TUs

#include <remappr/behavior.h>

#include "behavior_internal.h"

/* Sticky keys are core, so the one-shot layer is consumed here rather than in
 * the tap-hold TU that also calls it. */
void eng_consume_sticky_layer(struct remappr_engine *e)
{
	e->sticky_layer = -1;
}

/* Force the pending decision (if any) to a tap — used on pool exhaustion and
 * queue overflow so a dropped event can never strand a tap-hold wait (§24). A
 * tap-dance fires, a leader closes. Each check is false for a family the image
 * built out. */
void eng_force_resolve(struct remappr_engine *e)
{
	if (eng_pending_active(e)) {
		e->stats.forced_resolves++;
		eng_resolve_as_tap(e, false);
	}
	if (eng_tapdance_active(e)) {
		e->stats.forced_resolves++;
		eng_resolve_tapdance(e);
		if (eng_pending_active(e)) {
			/* The key is still down and the dance picked a tap-hold. */
			eng_resolve_as_tap(e, false);
		}
	}
	if (eng_leader_active(e)) {
		eng_leader_cancel(e);
	}
}

bool eng_position_in_list(const uint16_t *list, uint8_t n, uint16_t pos)
{
	for (uint8_t i = 0; i < n; i++) {
		if (list[i] == pos) {
			return true;
		}
	}
	return false;
}
