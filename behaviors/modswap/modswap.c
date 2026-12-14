/*
 * &modswap: pick a behavior by the held modifiers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void modswap_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	struct remappr_pos_state *ps = &e->pos[pos];
	/* `hold` = trigger mod mask; morph iff ALL those mods are held,
	 * or ANY of them with MORPH_ANY_MOD (grave-escape: Shift OR GUI).
	 * sub[0] = unmorphed, sub[1] = morphed (§43.3). */
	uint8_t trig = (uint8_t)bh->hold;
	bool any = (bh->flags & REMAPPR_BHF_MORPH_ANY_MOD) != 0U;
	bool morphed = trig != 0U &&
		       (any ? (e->held_mods & trig) != 0U
			    : (e->held_mods & trig) == trig);
	const struct remappr_behavior *sub =
		remappr_keymap_sub(e->km, bh, morphed ? 1U : 0U);

	if (sub == NULL) {
		return;
	}
	/* A sub may itself be a composite; the decoder range-checks the
	 * links but cannot rule out a cycle, so bound the nesting rather
	 * than recurse until the stack overflows. */
	if (e->composite_depth >= REMAPPR_BEHAVIOR_COMPOSITE_DEPTH) {
		e->stats.composite_cutoffs++;
		return;
	}
	/* Optionally drop mods from the report while morphed,
	 * restored when this position releases. A non-zero `tap` is the
	 * explicit suppress mask (keep-mods = trigger & ~kept);
	 * tap = 0 suppresses the whole trigger mask (legacy blobs). */
	if (morphed &&
	    (bh->flags & REMAPPR_BHF_MORPH_SUPPRESS_MODS) != 0U) {
		uint8_t sup = (uint8_t)bh->tap;

		if (sup == 0U) {
			sup = trig;
		}
		ps->morph_suppress = sup;
		e->suppress_mods = (uint8_t)(e->suppress_mods | sup);
	}
	e->composite_depth++;
	eng_apply_behavior(e, pos, sub, ctx->ev, ctx->prev_input, ctx->have_prev);
	e->composite_depth--;
}
