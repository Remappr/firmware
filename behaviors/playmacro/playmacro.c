/*
 * &playmacro: play a recorded macro.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
