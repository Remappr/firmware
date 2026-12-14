/*
 * &setbase: change the base layer.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void setbase_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	if (!eng_layer_valid(e, bh->hold)) {
		return;
	}
	e->base_layer = (uint8_t)bh->hold;
}
