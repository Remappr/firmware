/*
 * Remappr behavior engine — keymap macros (§43.5): a REMAPPR_BH_MACRO key plays
 * keymap->macros[tap] through the macro player (behavior_macro_player.c). Built
 * with the macros family (CONFIG_REMAPPR_BEHAVIOR_MACROS), which also owns the
 * dynamic record / play slots (behavior_internal.h). Pure C; all engine state
 * lives in the caller-owned struct remappr_engine.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior.h>

#include "behavior_internal.h"

void eng_start_macro(struct remappr_engine *e, uint16_t pos,
			const struct remappr_behavior *bh)
{
	if (e->km->macros == NULL || bh->tap >= e->km->num_macros) {
		return; /* ignore a bad index */
	}
	eng_start_macro_direct(e, pos, &e->km->macros[bh->tap]); /* one at a time */
}
