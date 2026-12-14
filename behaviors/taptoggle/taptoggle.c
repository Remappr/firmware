/*
 * &taptoggle: hold for a layer, tap to toggle it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void taptoggle_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	/* Hold past term = momentary layer; tap = toggle it (§5.2-B). The split
	 * runs through the shared tap-hold pending machinery. */
	eng_start_pending(e, pos, bh, ctx->ev->time_us);
}
