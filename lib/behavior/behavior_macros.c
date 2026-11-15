/*
 * Remappr behavior engine — keymap macros (§43.5): a REMAPPR_BH_MACRO key plays
 * keymap->macros[tap] through the macro player (behavior_macro_player.c). Built
 * with the macros family (CONFIG_REMAPPR_BEHAVIOR_MACROS), which also owns the
 * dynamic record / play slots (behavior_internal.h). Pure C; all engine state
 * lives in the caller-owned struct remappr_engine.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

void eng_start_macro(struct remappr_engine *e, uint16_t pos,
			const struct remappr_behavior *bh)
{
	struct remappr_macro_player *m = &e->mac;

	if (m->active || e->km->macros == NULL ||
	    bh->tap >= e->km->num_macros) {
		return; /* one macro at a time; ignore bad index */
	}
	m->active = true;
	m->waiting = false;
	m->pause_release = false;
	m->invoker_down = true;
	m->invoke_pos = pos;
	m->macro = &e->km->macros[bh->tap];
	m->step_idx = 0U;
	m->held_mods = 0U;
	m->held_key_count = 0U;
	m->pending_tap_usage = 0U;
	eng_macro_pump(e);
}
