/*
 * &mods: hold modifiers together with a key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void mods_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	/* Hold `hold` mods while `tap` is down (one-slot chord, §5.2-A). Set the
	 * mods first so output_usage's single emit shows mods+key together; both
	 * are owned by this position, so release_pos_output retracts them. */
	uint8_t mods = (uint8_t)bh->hold;
	struct remappr_pos_state *ps = &e->pos[pos];

	eng_consume_sticky_layer(e);
	if (mods != 0U) {
		e->held_mods |= mods;
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
		ps->has_output = true;
	}
	eng_output_usage(e, pos, bh->tap);
}
