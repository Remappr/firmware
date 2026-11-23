/*
 * &repeat: repeat the last key.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior_api.h>

static inline void repeat_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)bh;
	eng_consume_sticky_layer(e);
	eng_output_repeat(e, pos);
}
