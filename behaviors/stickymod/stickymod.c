/*
 * &stickymod: apply modifiers to the next key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void stickymod_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	e->sticky_mods = (uint8_t)(e->sticky_mods | (uint8_t)bh->hold);
	e->sticky_armed = true;
	eng_sticky_arm_deadline(e, bh);
}
