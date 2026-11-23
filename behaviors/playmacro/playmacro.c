/*
 * &playmacro: play a recorded macro.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/behavior_api.h>

static inline void playmacro_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	/* Replay a recorded dynamic-macro slot (§5.2-D). */
	eng_dynmacro_play(e, pos, (uint8_t)bh->tap);
}
