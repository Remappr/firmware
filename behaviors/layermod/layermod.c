/*
 * &layermod: hold a layer and modifiers together.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void layermod_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	/* Momentary layer + held mods (§5.2-B): push the layer and assert the
	 * mods, both owned by this position so its release pops / clears them. */
	uint8_t mods = (uint8_t)bh->tap;
	struct remappr_pos_state *ps = &e->pos[pos];

	eng_push_owned_layer(e, pos, bh->hold);
	if (mods != 0U) {
		e->held_mods |= mods;
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
	}
	ps->has_output = true;
	eng_emit(e);
}
