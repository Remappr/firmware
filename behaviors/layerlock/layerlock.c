/*
 * &layerlock: pin the current top layer until pressed again.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void layerlock_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	(void)bh;
	/* Pin the current top layer until re-pressed (§5.2-B). */
	eng_toggle_layer(e, active_layer_now(e));
}
