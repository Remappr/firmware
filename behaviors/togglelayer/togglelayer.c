/*
 * &togglelayer: turn a layer on or off.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior_api.h>

static inline void togglelayer_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	eng_toggle_layer(e, bh->hold);
}
