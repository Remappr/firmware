/*
 * &macro: play a macro.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior_api.h>

static inline void macro_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	eng_consume_sticky_layer(e);
	eng_start_macro(e, pos, bh);
}
