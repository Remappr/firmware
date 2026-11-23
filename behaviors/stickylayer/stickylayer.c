/*
 * &stickylayer: apply a layer to the next key.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior_api.h>

static inline void stickylayer_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	if (!eng_layer_valid(e, bh->hold)) {
		return;
	}
	e->sticky_layer = (int16_t)bh->hold;
}
